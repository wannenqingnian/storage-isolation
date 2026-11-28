// SPDX-License-Identifier: Apache-2.0
#include "posix/export_engine.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <utility>
#include <vector>

namespace yg {
namespace posix {
namespace pkg = storage_isolation::v1;
namespace {
class Fd {
public:
    explicit Fd(int fd = -1) : fd_(fd) {}
    ~Fd() { if (fd_ >= 0) close(fd_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    Fd(Fd&& other) noexcept : fd_(std::exchange(other.fd_, -1)) {}
    Fd& operator=(Fd&& other) noexcept {
        if (fd_ >= 0) close(fd_);
        fd_ = std::exchange(other.fd_, -1);
        return *this;
    }
    int get() const { return fd_; }
private:
    int fd_;
};

std::string CanonicalUserZeroPath(const std::string& raw_path) {
    static constexpr const char kUserZero[] = "/data/user/0/";
    if (raw_path.rfind(kUserZero, 0) == 0) {
        struct stat st{};
        if (lstat("/data/user/0", &st) == 0 && S_ISLNK(st.st_mode)) {
            return std::string("/data/data/") + raw_path.substr(sizeof(kUserZero) - 1);
        }
    } else if (raw_path == "/data/user/0") {
        struct stat st{};
        if (lstat("/data/user/0", &st) == 0 && S_ISLNK(st.st_mode)) {
            return "/data/data";
        }
    }
    return raw_path;
}

// Walk from / with openat(O_NOFOLLOW), including every ancestor of a root.
Fd OpenDir(const std::string& raw_path, bool create) {
    const std::string path = CanonicalUserZeroPath(raw_path);
    Fd current(open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    size_t start = 1;
    while (current.get() >= 0 && start < path.size()) {
        const size_t end = path.find('/', start);
        const std::string part = path.substr(start, end - start);
        if (create && mkdirat(current.get(), part.c_str(), 0755) < 0 && errno != EEXIST) return Fd();
        current = Fd(openat(current.get(), part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return current;
}

std::string Join(const std::string& a, const std::string& b) {
    return b.empty() ? a : a + "/" + b;
}

bool SameFile(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

bool ShouldInspectProcTarget(const char* target, size_t len) {
    if (len == 0 || target[0] != '/') return false;
    static constexpr const char* kSkippedPrefixes[] = {
        "/dev/", "/proc/", "/sys/", "/system/", "/vendor/", "/apex/", "/odm/", "/product/", "/linkerconfig/",
    };
    for (const char* prefix : kSkippedPrefixes) {
        const size_t prefix_len = strlen(prefix);
        if (len >= prefix_len && memcmp(target, prefix, prefix_len) == 0) return false;
    }
    return true;
}

bool HasAncestor(const std::string& path, const struct stat& root) {
    std::string prefix = CanonicalUserZeroPath(path);
    while (!prefix.empty()) {
        Fd fd = OpenDir(prefix, false);
        struct stat st{};
        if (fd.get() < 0 || fstat(fd.get(), &st) < 0) return true;
        if (SameFile(st, root)) return true;
        const size_t slash = prefix.rfind('/');
        if (slash == 0) break;
        prefix.resize(slash);
    }
    return false;
}

bool WriteAll(int fd, const char* data, size_t size) {
    while (size) {
        const ssize_t n = write(fd, data, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        data += n;
        size -= static_cast<size_t>(n);
    }
    return true;
}

bool LinkFallback(int value) {
    return value == EXDEV || value == EPERM || value == EOPNOTSUPP ||
           value == EMLINK || value == EACCES;
}
}  // namespace

ExportEngine::ExportEngine(std::string data_root) : data_root_(std::move(data_root)) {
    event_fd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
}
ExportEngine::~ExportEngine() {
    Stop();
    if (event_fd_ >= 0) close(event_fd_);
}

pkg::ExportControlReply ExportEngine::Status() {
    std::lock_guard<std::mutex> lock(mutex_);
    pkg::ExportControlReply reply;
    reply.set_ok(true);
    *reply.mutable_metrics() = snapshot_;
    if (snapshot_.running()) *reply.mutable_active_config() = config_;
    return reply;
}

pkg::ExportControlReply ExportEngine::Start(pkg::ExportEngineConfig config) {
    pkg::ExportControlReply reply;
    if (thread_.joinable()) {
        reply = Status();
        reply.set_ok(false);
        reply.set_error("export engine already started; stop before replacing rules");
        return reply;
    }
    std::string error = core::ValidateExportConfig(config);
    if (error.empty() && (!core::IsExportPath(data_root_, true))) error = "invalid daemon data root";
    // Reject inode aliases as well as lexical overlaps (e.g. bind-mounted roots).
    for (const auto& rule : config.rules()) {
        if (!error.empty()) break;
        for (const auto& root : {rule.source_dir(), rule.target_dir()}) {
            if (root.size() <= data_root_.size() && core::ExportPathsOverlap(root, data_root_)) {
                error = "export roots must not contain daemon metadata or logs";
            }
        }
        if (!error.empty()) break;
        Fd source = OpenDir(rule.source_dir(), false);
        Fd target = OpenDir(rule.target_dir(), true);
        struct stat src{}, dst{};
        if (source.get() < 0 || target.get() < 0 || fstat(source.get(), &src) < 0 ||
            fstat(target.get(), &dst) < 0) {
            error = "cannot open export roots without symlinks";
            break;
        }
        for (const auto& other : config.rules()) {
            Fd other_source = OpenDir(other.source_dir(), false);
            struct stat other_stat{};
            if (other_source.get() < 0 || fstat(other_source.get(), &other_stat) < 0 ||
                HasAncestor(other.source_dir(), dst) || HasAncestor(rule.target_dir(), other_stat)) {
                error = "export roots alias or contain each other";
                break;
            }
        }
    }
    if (!error.empty()) {
        reply.set_error(error);
        return reply;
    }
    if (!config.max_queue_events()) config.set_max_queue_events(1024);
    if (!config.max_watches()) config.set_max_watches(4096);
    if (!config.log_max_bytes()) config.set_log_max_bytes(1024 * 1024);
    if (!config.log_max_files()) config.set_log_max_files(3);
    config_ = std::move(config);
    metrics_.Clear();
    notify_fd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    wake_fd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    Fd log_dir = OpenDir(data_root_, true);
    if (log_dir.get() >= 0) log_dir_fd_ = fcntl(log_dir.get(), F_DUPFD_CLOEXEC, 0);
    if (notify_fd_ < 0 || wake_fd_ < 0 || log_dir_fd_ < 0 || event_fd_ < 0) {
        Stop();
        reply.set_error("cannot initialize export engine descriptors");
        return reply;
    }
    stopping_ = false;
    metrics_.set_running(true);
    Publish();
    thread_ = std::thread(&ExportEngine::Run, this);
    return Status();
}

pkg::ExportControlReply ExportEngine::Stop() {
    stopping_ = true;
    if (thread_.joinable()) {
        const uint64_t one = 1;
        const ssize_t ignored = write(wake_fd_, &one, sizeof(one));
        (void)ignored;
        thread_.join();
    }
    for (int* fd : {&notify_fd_, &wake_fd_, &log_dir_fd_}) {
        if (*fd >= 0) close(*fd);
        *fd = -1;
    }
    watches_.clear();
    metrics_.set_running(false);
    metrics_.set_active_watches(0);
    metrics_.set_queued_events(0);
    Publish();
    return Status();
}

pkg::ExportControlReply ExportEngine::StopRules(const pkg::ExportEngineConfig& selection) {
    if (selection.rules_size() == 0) return Stop();
    pkg::ExportEngineConfig remaining = config_;
    remaining.clear_rules();
    size_t matched = 0;
    for (const auto& rule : config_.rules()) {
        bool remove = false;
        for (const auto& selected : selection.rules()) {
            if (rule.package_name() == selected.package_name() && rule.user_id() == selected.user_id() &&
                rule.source_dir() == selected.source_dir() && rule.target_dir() == selected.target_dir()) {
                remove = true;
            }
        }
        if (remove) ++matched;
        else *remaining.add_rules() = rule;
    }
    if (matched != static_cast<size_t>(selection.rules_size())) {
        auto reply = Status();
        reply.set_ok(false);
        reply.set_error("stop rules must uniquely match active package/user/source/target mappings");
        return reply;
    }
    Stop();
    return remaining.rules_size() ? Start(std::move(remaining)) : Status();
}

ExportEngine::OpenWriterSnapshot ExportEngine::CaptureOpenWriters() {
    OpenWriterSnapshot snapshot;
    DIR* processes = opendir("/proc");
    if (!processes) {
        snapshot.restricted = true;
        return snapshot;
    }
    char target[4096];
    while (!stopping_) {
        const dirent* process = readdir(processes);
        if (!process) break;
        if (process->d_name[0] < '0' || process->d_name[0] > '9') continue;
        const std::string base = std::string("/proc/") + process->d_name;
        DIR* descriptors = opendir((base + "/fd").c_str());
        if (!descriptors) {
            if (errno == EACCES || errno == EPERM) snapshot.restricted = true;
            continue;
        }
        while (!stopping_) {
            const dirent* descriptor = readdir(descriptors);
            if (!descriptor) break;
            if (descriptor->d_name[0] == '.') continue;
            const std::string fd_path = base + "/fd/" + descriptor->d_name;
            const ssize_t target_len = readlink(fd_path.c_str(), target, sizeof(target));
            if (target_len < 0) {
                if (errno == EACCES || errno == EPERM) snapshot.restricted = true;
                continue;
            }
            if (!ShouldInspectProcTarget(target, static_cast<size_t>(target_len))) continue;
            FILE* info = fopen((base + "/fdinfo/" + descriptor->d_name).c_str(), "re");
            if (!info) {
                if (errno == EACCES || errno == EPERM) snapshot.restricted = true;
                continue;
            }
            char line[256];
            unsigned flags = 0;
            while (fgets(line, sizeof(line), info)) {
                if (sscanf(line, "flags:\t%o", &flags) == 1) break;
            }
            fclose(info);
            if ((flags & O_ACCMODE) == O_RDONLY) continue;
            struct stat st{};
            if (stat(fd_path.c_str(), &st) < 0) {
                if (errno == EACCES || errno == EPERM) snapshot.restricted = true;
                continue;
            }
            if (S_ISREG(st.st_mode)) snapshot.files.emplace_back(st.st_dev, st.st_ino);
        }
        closedir(descriptors);
    }
    closedir(processes);
    std::sort(snapshot.files.begin(), snapshot.files.end());
    snapshot.files.erase(std::unique(snapshot.files.begin(), snapshot.files.end()), snapshot.files.end());
    snapshot.valid = !stopping_;
    return snapshot;
}

bool ExportEngine::HasWriter(const struct stat& file, bool strict, const OpenWriterSnapshot* writers) {
    if (writers && writers->valid) {
        const std::pair<dev_t, ino_t> needle(file.st_dev, file.st_ino);
        const bool writing = std::binary_search(writers->files.begin(), writers->files.end(), needle);
        if (writers->restricted && strict &&
            metrics_.last_error() != "procfs writer inspection incomplete; scan copies deferred until close events") {
            Error("procfs writer inspection incomplete; scan copies deferred until close events");
        }
        return writing || (writers->restricted && strict) || stopping_;
    }
    bool unknown = false;
    bool writing = false;
    DIR* processes = opendir("/proc");
    if (!processes) return strict;
    char target[4096];
    while (!stopping_ && !writing) {
        const dirent* process = readdir(processes);
        if (!process) break;
        if (process->d_name[0] < '0' || process->d_name[0] > '9') continue;
        const std::string base = std::string("/proc/") + process->d_name;
        DIR* descriptors = opendir((base + "/fd").c_str());
        if (!descriptors) {
            if (errno == EACCES || errno == EPERM) unknown = true;
            continue;
        }
        while (!stopping_) {
            const dirent* descriptor = readdir(descriptors);
            if (!descriptor) break;
            if (descriptor->d_name[0] == '.') continue;
            const std::string name = descriptor->d_name;
            const std::string fd_path = base + "/fd/" + name;
            const ssize_t target_len = readlink(fd_path.c_str(), target, sizeof(target));
            if (target_len < 0) {
                if (errno == EACCES || errno == EPERM) unknown = true;
                continue;
            }
            if (!ShouldInspectProcTarget(target, static_cast<size_t>(target_len))) continue;
            struct stat st{};
            if (stat(fd_path.c_str(), &st) < 0) {
                if (errno == EACCES || errno == EPERM) unknown = true;
                continue;
            }
            if (!SameFile(file, st)) continue;
            FILE* info = fopen((base + "/fdinfo/" + name).c_str(), "re");
            if (!info) {
                if (errno == EACCES || errno == EPERM) unknown = true;
                continue;
            }
            char line[256];
            unsigned flags = 0;
            while (fgets(line, sizeof(line), info)) {
                if (sscanf(line, "flags:\t%o", &flags) == 1) break;
            }
            fclose(info);
            if ((flags & O_ACCMODE) != O_RDONLY) { writing = true; break; }
        }
        closedir(descriptors);
    }
    closedir(processes);
    // If procfs is restricted, defer scan copies rather than publish an open writer.
    if (unknown && strict && metrics_.last_error() != "procfs writer inspection incomplete; scan copies deferred until close events") {
        Error("procfs writer inspection incomplete; scan copies deferred until close events");
    }
    return writing || (unknown && strict) || stopping_;
}

void ExportEngine::Publish() {
    std::lock_guard<std::mutex> lock(mutex_);
    metrics_.set_active_watches(static_cast<uint32_t>(watches_.size()));
    snapshot_ = metrics_;
}

std::deque<pkg::Event> ExportEngine::TakeEvents() {
    uint64_t count;
    const ssize_t ignored = read(event_fd_, &count, sizeof(count));
    (void)ignored;
    std::lock_guard<std::mutex> lock(mutex_);
    return events_;
}

void ExportEngine::Acknowledge(uint64_t event_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = events_.begin(); it != events_.end(); ++it) {
        if (it->event_id() == event_id) {
            events_.erase(it);
            break;
        }
    }
}

size_t ExportEngine::pending_events() {
    std::lock_guard<std::mutex> lock(mutex_);
    return events_.size();
}

void ExportEngine::Log(const std::string& message) {
    if (log_dir_fd_ < 0) return;
    for (unsigned i = config_.log_max_files() + 1; i <= 16; ++i) {
        const std::string old = "export.log." + std::to_string(i);
        unlinkat(log_dir_fd_, old.c_str(), 0);
    }
    struct stat st{};
    if (fstatat(log_dir_fd_, "export.log", &st, AT_SYMLINK_NOFOLLOW) == 0 &&
        static_cast<uint64_t>(st.st_size) + message.size() + 1 > config_.log_max_bytes()) {
        for (unsigned i = config_.log_max_files(); i > 0; --i) {
            const std::string from = i == 1 ? "export.log" : "export.log." + std::to_string(i - 1);
            const std::string to = "export.log." + std::to_string(i);
            renameat(log_dir_fd_, from.c_str(), log_dir_fd_, to.c_str());
        }
    }
    Fd fd(openat(log_dir_fd_, "export.log", O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600));
    if (fd.get() >= 0) {
        const std::string line = message.substr(0, static_cast<size_t>(config_.log_max_bytes() - 1)) + "\n";
        WriteAll(fd.get(), line.data(), line.size());
    }
}

void ExportEngine::Error(const std::string& error) {
    metrics_.set_last_error(error);
    Log(error);
}

void ExportEngine::AddWatch(int rule, const std::string& path, int fd) {
    for (const auto& item : watches_) {
        if (item.second.rule == rule && item.second.path == path) return;
    }
    if (watches_.size() >= config_.max_watches()) {
        metrics_.set_watches_skipped(metrics_.watches_skipped() + 1);
        return;
    }
    const std::string proc_path = "/proc/self/fd/" + std::to_string(fd);
    const int wd = inotify_add_watch(notify_fd_, proc_path.c_str(),
        IN_CREATE | IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM | IN_DELETE |
        IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR);
    if (wd < 0) {
        metrics_.set_watches_skipped(metrics_.watches_skipped() + 1);
        Error(std::string("inotify_add_watch: ") + strerror(errno));
        return;
    }
    const auto found = watches_.find(wd);
    if (found != watches_.end()) {
        Error("directory inode appears under multiple source paths");
        return;
    }
    watches_[wd] = {rule, path};
    metrics_.set_watches_added(metrics_.watches_added() + 1);
}

void ExportEngine::Scan(int rule, const std::string& path, unsigned depth, bool copy,
                        const OpenWriterSnapshot* writers) {
    if (stopping_) return;
    if (depth > 128) { Error("export directory depth exceeds 128"); return; }
    OpenWriterSnapshot owned_snapshot;
    if (copy && !writers) {
        owned_snapshot = CaptureOpenWriters();
        writers = &owned_snapshot;
    }
    Fd fd = OpenDir(Join(config_.rules(rule).source_dir(), path), false);
    if (fd.get() < 0) { Error("cannot scan source directory: " + path); return; }
    AddWatch(rule, path, fd.get());
    DIR* dir = fdopendir(fcntl(fd.get(), F_DUPFD_CLOEXEC, 0));
    if (!dir) { Error("fdopendir failed"); return; }
    while (!stopping_) {
        const dirent* entry = readdir(dir);
        if (!entry) break;
        const std::string name = entry->d_name;
        if (name == "." || name == "..") continue;
        const std::string relative = path.empty() ? name : path + "/" + name;
        if (!core::IsExportPath(relative, false)) continue;
        struct stat st{};
        if (fstatat(fd.get(), name.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) continue;
        if (S_ISDIR(st.st_mode)) Scan(rule, relative, depth + 1, copy, writers);
        else if (copy && S_ISREG(st.st_mode)) Export({rule, relative, false}, true, writers);
    }
    closedir(dir);
}

void ExportEngine::Export(const core::ExportEvent& event, bool scan, const OpenWriterSnapshot* writers) {
    if (!core::IsExportPath(event.path, false)) return;
    const auto& rule = config_.rules(event.rule);
    if (event.deleted && !rule.propagate_delete()) {
        metrics_.set_events_ignored(metrics_.events_ignored() + 1);
        return;
    }
    const size_t slash = event.path.rfind('/');
    const std::string parent = slash == std::string::npos ? "" : event.path.substr(0, slash);
    const std::string name = event.path.substr(slash == std::string::npos ? 0 : slash + 1);
    Fd target = OpenDir(Join(rule.target_dir(), parent), !event.deleted);
    bool ok = false;
    std::string failure;
    if (target.get() < 0) {
        if (event.deleted && errno == ENOENT) return;
        failure = "cannot open target directory";
    } else if (event.deleted) {
        // unlinkat without AT_REMOVEDIR never follows links or removes directories.
        ok = unlinkat(target.get(), name.c_str(), 0) == 0;
        if (!ok && errno == ENOENT) return;
        if (ok) metrics_.set_deletes_propagated(metrics_.deletes_propagated() + 1);
    } else {
        Fd source_dir = OpenDir(Join(rule.source_dir(), parent), false);
        Fd source(source_dir.get() < 0 ? -1 : openat(source_dir.get(), name.c_str(),
            O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
        struct stat before{}, after{};
        if (source.get() < 0 || fstat(source.get(), &before) < 0 || !S_ISREG(before.st_mode)) {
            metrics_.set_events_ignored(metrics_.events_ignored() + 1);
            return;
        }
        struct stat existing{};
        if (scan && fstatat(target.get(), name.c_str(), &existing, AT_SYMLINK_NOFOLLOW) == 0 &&
            S_ISREG(existing.st_mode) && existing.st_size == before.st_size &&
            existing.st_mtim.tv_sec == before.st_mtim.tv_sec && existing.st_mtim.tv_nsec == before.st_mtim.tv_nsec) return;
        // Inspect after fstat for every file, including writers opened during a long scan.
        if (HasWriter(before, scan, writers)) return;
        const std::string temp = ".yg-tmp-" + std::to_string(getpid()) + "-" + std::to_string(++sequence_);
        bool linked = false;
        bool copy = true;
        if (rule.backend() == pkg::EXPORT_BACKEND_HARD_LINK) {
            linked = linkat(source_dir.get(), name.c_str(), target.get(), temp.c_str(), 0) == 0;
            if (linked) {
                struct stat link_stat{};
                ok = fstatat(target.get(), temp.c_str(), &link_stat, AT_SYMLINK_NOFOLLOW) == 0 &&
                     S_ISREG(link_stat.st_mode) && SameFile(before, link_stat);
                copy = false;
            } else if (LinkFallback(errno)) {
                metrics_.set_hardlink_fallbacks(metrics_.hardlink_fallbacks() + 1);
            } else {
                copy = false;
            }
        }
        bool created = linked;
        if (copy) {
            Fd out(openat(target.get(), temp.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0644));
            created = out.get() >= 0;
            ok = created;
            char buffer[64 * 1024];
            while (ok && !stopping_) {
                const ssize_t n = read(source.get(), buffer, sizeof(buffer));
                if (n < 0 && errno == EINTR) continue;
                if (n == 0) break;
                if (n < 0 || !WriteAll(out.get(), buffer, static_cast<size_t>(n))) { ok = false; break; }
            }
            if (ok) {
                // Preserve mtime so recovery scans can skip unchanged completed copies.
                const timespec times[2] = {{0, UTIME_OMIT}, before.st_mtim};
                futimens(out.get(), times);
                ok = !stopping_ && fsync(out.get()) == 0;
            }
        }
        if (ok) {
            ok = fstat(source.get(), &after) == 0 && before.st_size == after.st_size &&
                 before.st_mtim.tv_sec == after.st_mtim.tv_sec && before.st_mtim.tv_nsec == after.st_mtim.tv_nsec &&
                 (linked || (before.st_ctim.tv_sec == after.st_ctim.tv_sec &&
                             before.st_ctim.tv_nsec == after.st_ctim.tv_nsec));
        }
        if (ok) ok = renameat(target.get(), temp.c_str(), target.get(), name.c_str()) == 0;
        if (created && !ok) unlinkat(target.get(), temp.c_str(), 0);
        if (ok && fsync(target.get()) < 0 && errno != EINVAL && errno != EROFS) Error("target directory fsync failed");
    }
    if (!ok) {
        metrics_.set_exports_failed(metrics_.exports_failed() + 1);
        Error(failure.empty() ? "export failed or source changed: " + event.path : failure + ": " + event.path);
        return;
    }
    if (!event.deleted) metrics_.set_exports_succeeded(metrics_.exports_succeeded() + 1);
    pkg::Event push;
    push.set_event_id(++sequence_);
    push.set_timestamp_ms(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    push.set_source("export-engine");
    push.set_kind(event.deleted ? 2 : 1);
    push.set_detail(Join(rule.target_dir(), event.path));
    std::lock_guard<std::mutex> lock(mutex_);
    while (events_.size() >= config_.max_queue_events()) {
        events_.pop_front();
        metrics_.set_events_dropped(metrics_.events_dropped() + 1);
    }
    events_.push_back(std::move(push));
    const uint64_t one = 1;
    const ssize_t ignored = write(event_fd_, &one, sizeof(one));
    (void)ignored;
}

void ExportEngine::ReadEvents(core::ExportQueue& queue, bool& rescan) {
    alignas(inotify_event) char buffer[64 * 1024];
    // Bound each drain so a busy writer cannot starve export work or stop.
    for (int batch = 0; batch < 16 && !stopping_; ++batch) {
        const ssize_t count = read(notify_fd_, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        for (size_t offset = 0; offset < static_cast<size_t>(count);) {
            const auto* event = reinterpret_cast<const inotify_event*>(buffer + offset);
            offset += sizeof(inotify_event) + event->len;
            metrics_.set_events_received(metrics_.events_received() + 1);
            if (event->mask & IN_Q_OVERFLOW) { rescan = true; continue; }
            const auto it = watches_.find(event->wd);
            if (it == watches_.end()) continue;
            const Watch watch = it->second;
            if (event->mask & (IN_IGNORED | IN_DELETE_SELF | IN_MOVE_SELF)) {
                if (!(event->mask & IN_IGNORED)) inotify_rm_watch(notify_fd_, event->wd);
                watches_.erase(it);
                metrics_.set_watches_removed(metrics_.watches_removed() + 1);
                rescan = true;
                continue;
            }
            if (!event->len) continue;
            const std::string path = watch.path.empty() ? event->name : watch.path + "/" + event->name;
            if (!core::IsExportPath(path, false)) continue;
            if (event->mask & IN_ISDIR) {
                if (event->mask & (IN_CREATE | IN_MOVED_TO)) {
                    // A new directory can already contain files before its watch is installed.
                    Scan(watch.rule, path, 0, true);
                }
                if (event->mask & (IN_MOVED_FROM | IN_DELETE)) rescan = true;
            } else if (event->mask & (IN_CLOSE_WRITE | IN_MOVED_TO | IN_DELETE | IN_MOVED_FROM)) {
                queue.Push({watch.rule, path, (event->mask & (IN_DELETE | IN_MOVED_FROM)) != 0}, metrics_);
            } else {
                metrics_.set_events_ignored(metrics_.events_ignored() + 1);
            }
        }
    }
}

void ExportEngine::Run() {
    Log("export engine started");
    core::ExportQueue queue(config_.max_queue_events());
    {
        const OpenWriterSnapshot writers = CaptureOpenWriters();
        for (int i = 0; i < config_.rules_size() && !stopping_; ++i) Scan(i, "", 0, true, &writers);
    }
    Publish();
    auto last_scan = std::chrono::steady_clock::now();
    while (!stopping_) {
        pollfd fds[] = {{notify_fd_, POLLIN, 0}, {wake_fd_, POLLIN, 0}};
        const int ready = poll(fds, 2, 250);
        if (ready < 0 && errno != EINTR) { Error("export poll failed"); break; }
        if (stopping_) break;
        bool rescan = false;
        ReadEvents(queue, rescan);
        rescan = queue.TakeOverflow() || rescan;
        metrics_.set_queued_events(static_cast<uint32_t>(queue.size()));
        Publish();
        core::ExportEvent event;
        while (!stopping_ && queue.Pop(event)) Export(event);
        // Retry missing roots/watches and copy files missed while watch-limited.
        const auto now = std::chrono::steady_clock::now();
        if (rescan || now - last_scan >= std::chrono::seconds(30)) {
            metrics_.set_overflow_resyncs(metrics_.overflow_resyncs() + (rescan ? 1 : 0));
            // Recreate the descriptor to discard moved-directory watches and stale wd events.
            const int fresh = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
            if (fresh < 0) { Error("cannot rebuild export watches"); break; }
            metrics_.set_watches_removed(metrics_.watches_removed() + watches_.size());
            close(notify_fd_);
            notify_fd_ = fresh;
            watches_.clear();
            const OpenWriterSnapshot writers = CaptureOpenWriters();
            for (int i = 0; i < config_.rules_size() && !stopping_; ++i) Scan(i, "", 0, true, &writers);
            last_scan = now;
        }
        metrics_.set_queued_events(static_cast<uint32_t>(queue.size()));
        Publish();
    }
    Log("export engine stopped");
    metrics_.set_running(false);
    Publish();
}
}  // namespace posix
}  // namespace yg
