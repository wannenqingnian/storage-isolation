// SPDX-License-Identifier: Apache-2.0
#include "posix/monitor_service.h"
#include "posix/mount_ops.h"
#include "posix/policy_store.h"
#include "core/export_rules.h"
#include "core/app_operation.h"
#include "core/policy.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/fanotify.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <fstream>
#include <set>
#include <sstream>
#include <system_error>

namespace yg {
namespace posix {
namespace pkg = storage_isolation::v1;
namespace {
bool IsProviderOperation(const std::string& operation) {
    return operation == "provider_batch" || operation.rfind("media_", 0) == 0 ||
        operation.rfind("download_", 0) == 0 || operation.rfind("external_", 0) == 0;
}

bool IsProviderUri(const std::string& uri) {
    return uri == "content://media" || uri.rfind("content://media/", 0) == 0 ||
        uri == "content://downloads" || uri.rfind("content://downloads/", 0) == 0 ||
        uri == "content://com.android.providers.downloads.documents" ||
        uri.rfind("content://com.android.providers.downloads.documents/", 0) == 0 ||
        uri == "content://com.android.providers.media.documents" ||
        uri.rfind("content://com.android.providers.media.documents/", 0) == 0 ||
        uri == "content://com.android.externalstorage.documents" ||
        uri.rfind("content://com.android.externalstorage.documents/", 0) == 0;
}

std::string CanonicalUserDataPath(const std::string& path) {
    static constexpr const char kUserZero[] = "/data/user/0/";
    if (path.rfind(kUserZero, 0) != 0) return path;
    struct stat st{};
    if (lstat("/data/user/0", &st) == 0 && S_ISLNK(st.st_mode)) {
        return std::string("/data/data/") + path.substr(sizeof(kUserZero) - 1);
    }
    return path;
}

bool ShouldSkipPrivateUnderRoots(
    const google::protobuf::RepeatedPtrField<std::string>& roots,
    const std::string& path, const std::string& target = std::string(),
    const std::string& package = std::string()) {
    const auto matches_private = [&](const std::string& candidate) {
        if (candidate.empty() || !core::IsSharedStorageAppPrivatePath(candidate, package)) {
            return false;
        }
        for (const auto& root : roots) {
            if (core::MonitorContains(root, candidate) &&
                !core::IsSharedStorageAppPrivatePath(root, package)) {
                return true;
            }
        }
        return false;
    };
    return matches_private(path) && (target.empty() || matches_private(target));
}

std::string SharedStorageToBacking(const std::string& path) {
    static constexpr const char kPrefix[] = "/storage/emulated/";
    static constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;
    if (path.rfind(kPrefix, 0) != 0) return {};
    return "/data/media/" + path.substr(kPrefixLen);
}

std::string BackingToSharedStorage(const std::string& path) {
    static constexpr const char kPrefix[] = "/data/media/";
    static constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;
    if (path.rfind(kPrefix, 0) != 0) return {};
    return "/storage/emulated/" + path.substr(kPrefixLen);
}

int OpenDirectory(const std::string& raw_path) {
    const std::string path = CanonicalUserDataPath(raw_path);
    int fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    size_t start = 1;
    while (fd >= 0 && start < path.size()) {
        const size_t end = path.find('/', start);
        const std::string part = path.substr(start, end - start);
        const int next = openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        const int saved = errno;
        close(fd);
        fd = next;
        errno = saved;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return fd;
}

const std::pair<uint32_t, pkg::MonitorKind> kNames[] = {
    {IN_CREATE, pkg::MONITOR_CREATE}, {IN_DELETE, pkg::MONITOR_DELETE},
    {IN_MOVED_FROM, pkg::MONITOR_MOVED_FROM}, {IN_MOVED_TO, pkg::MONITOR_MOVED_TO},
    {IN_ATTRIB, pkg::MONITOR_ATTRIB}
};
const std::pair<uint32_t, pkg::MonitorKind> kAccess[] = {
    {IN_OPEN, pkg::MONITOR_OPEN}, {IN_ACCESS, pkg::MONITOR_ACCESS},
    {IN_MODIFY, pkg::MONITOR_MODIFY}, {IN_CLOSE_WRITE, pkg::MONITOR_CLOSE_WRITE},
    {IN_CLOSE_NOWRITE, pkg::MONITOR_CLOSE_READ}
};
static_assert(IN_OPEN == FAN_OPEN && IN_ACCESS == FAN_ACCESS && IN_MODIFY == FAN_MODIFY &&
              IN_CLOSE_WRITE == FAN_CLOSE_WRITE && IN_CLOSE_NOWRITE == FAN_CLOSE_NOWRITE,
              "fanotify and inotify access masks must match");

int64_t RetentionCutoffMs(pkg::MonitorRetention retention) {
    int64_t seconds = 7 * 24 * 60 * 60;
    switch (retention) {
        case pkg::MONITOR_RETENTION_ONE_HOUR: seconds = 60 * 60; break;
        case pkg::MONITOR_RETENTION_SIX_HOURS: seconds = 6 * 60 * 60; break;
        case pkg::MONITOR_RETENTION_ONE_DAY: seconds = 24 * 60 * 60; break;
        case pkg::MONITOR_RETENTION_THREE_DAYS: seconds = 3 * 24 * 60 * 60; break;
        case pkg::MONITOR_RETENTION_ONE_MONTH: seconds = 30 * 24 * 60 * 60; break;
        case pkg::MONITOR_RETENTION_FOREVER: return 0;
        case pkg::MONITOR_RETENTION_DEFAULT:
        case pkg::MONITOR_RETENTION_ONE_WEEK:
        default: break;
    }
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return now - seconds * 1000;
}
}  // namespace

MonitorService::MonitorService(std::string data_root) : data_root_(std::move(data_root)) {
    if (data_root_.empty()) return;
    const int dir = OpenDirectory(data_root_);
    if (dir < 0) return;
    const int fd = openat(dir, "monitor-history.pb", O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    close(dir);
    if (fd < 0) return;
    struct stat st{};
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 && !(st.st_mode & 0077) && st.st_size <= 16 * 1024 * 1024;
    std::string bytes;
    char buffer[8192];
    while (ok) {
        const ssize_t count = read(fd, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { if (count < 0) ok = false; break; }
        bytes.append(buffer, count);
        if (bytes.size() > 16 * 1024 * 1024) ok = false;
    }
    close(fd);
    pkg::MonitorReadReply snapshot;
    history_.Resize(4096);
    if (!ok || !snapshot.ParseFromString(bytes) || !history_.Restore(snapshot)) metrics_.set_last_error("cannot restore monitor history safely");
    Publish();
}

bool MonitorService::SaveHistoryLocked() {
    if (data_root_.empty() || !history_dirty_) return true;
    const std::string bytes = history_.Snapshot().SerializeAsString();
    const int dir = OpenDirectory(data_root_);
    if (dir < 0) return false;
    const int fd = openat(dir, "monitor-history.tmp", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK, 0600);
    struct stat st{};
    bool ok = fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 &&
        fchmod(fd, 0600) == 0 && bytes.size() <= 16 * 1024 * 1024;
    size_t offset = 0;
    while (ok && offset < bytes.size()) {
        const ssize_t count = write(fd, bytes.data() + offset, bytes.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) { ok = false; break; }
        offset += count;
    }
    ok = ok && fsync(fd) == 0 && renameat(dir, "monitor-history.tmp", dir, "monitor-history.pb") == 0 && fsync(dir) == 0;
    if (fd >= 0) close(fd);
    close(dir);
    if (ok) history_dirty_ = false;
    else metrics_.set_last_error("cannot persist monitor history");
    return ok;
}

MonitorService::~MonitorService() { Stop(); }

pkg::MonitorControlReply MonitorService::Status() {
    std::lock_guard<std::mutex> lock(mutex_);
    pkg::MonitorControlReply reply;
    reply.set_ok(true);
    *reply.mutable_metrics() = snapshot_;
    if (snapshot_.running()) *reply.mutable_active_config() = config_;
    return reply;
}

pkg::MonitorReadReply MonitorService::Read(const pkg::MonitorReadRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto reply = history_.Read(request.after_sequence(), request.limit());
    *reply.mutable_metrics() = snapshot_;
    return reply;
}

pkg::MonitorReadReply MonitorService::Query(const pkg::MonitorReadRequest& request) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto reply = history_.Query(request);
    *reply.mutable_metrics() = snapshot_;
    return reply;
}

pkg::MonitorControlReply MonitorService::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto previous = history_.Snapshot();
    history_.Reset(config_.max_events());
    history_dirty_ = true;
    pkg::MonitorControlReply reply;
    reply.set_ok(SaveHistoryLocked());
    if (!reply.ok()) { history_.Restore(previous); reply.set_error("cannot clear persisted history"); }
    metrics_.set_retained_records(history_.size());
    snapshot_ = metrics_;
    *reply.mutable_metrics() = snapshot_;
    return reply;
}

void MonitorService::Publish() {
    std::lock_guard<std::mutex> lock(mutex_);
    metrics_.set_active_watches(static_cast<uint32_t>(watches_.size()));
    metrics_.set_retained_records(static_cast<uint32_t>(history_.size()));
    snapshot_ = metrics_;
}

pkg::MonitorControlReply MonitorService::Start(pkg::MonitorConfig config) {
    if (thread_.joinable()) {
        auto reply = Status();
        reply.set_ok(false);
        reply.set_error("monitor already started; stop before replacing configuration");
        return reply;
    }
    pkg::MonitorControlReply reply;
    std::string error = core::ValidateMonitorConfig(config);
    for (const auto& root : config.roots()) {
        if (!error.empty()) break;
        const int fd = OpenDirectory(root);
        if (fd < 0) error = "cannot open monitor root without symlinks: " + root;
        else close(fd);
    }
    if (!error.empty()) { reply.set_error(error); return reply; }
    if (!config.max_events()) config.set_max_events(1024);
    if (!config.max_watches()) config.set_max_watches(2048);
    config_ = std::move(config);
    metrics_.Clear();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        history_.Resize(config_.max_events());
        if (history_.PruneBefore(RetentionCutoffMs(config_.retention()))) history_dirty_ = true;
    }
    wake_fd_ = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    stopping_ = false;
    kernel_watch_ = !core::ShouldUseAppOnlyMonitor(data_root_, config_);
    if (wake_fd_ < 0) error = "cannot initialize monitor descriptors";
    if (error.empty() && kernel_watch_) {
        notify_fd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (notify_fd_ < 0) error = "cannot initialize monitor descriptors";
        if (error.empty() && config_.backend() != pkg::MONITOR_BACKEND_INOTIFY && !SetupFanotify(error)) {
            if (fan_fd_ >= 0) close(fan_fd_);
            fan_fd_ = -1;
            if (config_.backend() == pkg::MONITOR_BACKEND_AUTO) {
                metrics_.set_fallback_reason(error);
                error.clear();
            }
        }
        metrics_.set_backend(fan_fd_ >= 0 ? pkg::MONITOR_BACKEND_FANOTIFY : pkg::MONITOR_BACKEND_INOTIFY);
        if (error.empty()) {
            for (const auto& root : config_.roots()) {
                if (!AddTree(root, 0)) { error = "cannot establish monitor root watch: " + root; break; }
            }
        }
    } else if (error.empty()) {
        metrics_.set_backend(pkg::MONITOR_BACKEND_AUTO);
        if (config_.include_system_processes()) {
            notify_fd_ = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
            if (notify_fd_ >= 0) {
                for (const auto& root : config_.roots()) {
                    const std::string backing = SharedStorageToBacking(root);
                    if (!backing.empty()) AddBackingTree(backing, 0);
                }
                if (!watches_.empty()) {
                    backing_watch_ = true;
                } else {
                    close(notify_fd_);
                    notify_fd_ = -1;
                }
            }
        }
    }
    if (!error.empty()) {
        Stop();
        reply.set_error(error);
        *reply.mutable_metrics() = Status().metrics();
        return reply;
    }
    metrics_.set_running(true);
    session_start_ms_ = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    last_overflow_ms_ = 0;
    if (!data_root_.empty()) {
        const int dir = OpenDirectory(data_root_);
        const int fd = dir < 0 ? -1 : openat(dir, "monitor.enabled", O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0) close(fd);
        if (dir >= 0) close(dir);
    }
    SetFuseMonitorFlag(true);
    // Startup scan can race with activity; it cannot reconstruct missed operations.
    if (kernel_watch_) {
        for (const auto& root : config_.roots()) Record(root, pkg::MONITOR_COVERAGE_GAP, pkg::MONITOR_BACKEND_INOTIFY, true);
    }
    Publish();
    try { thread_ = std::thread(&MonitorService::Run, this); }
    catch (const std::system_error& exception) {
        Stop();
        reply.set_error(exception.what());
        return reply;
    }
    return Status();
}

pkg::MonitorControlReply MonitorService::Stop() {
    stopping_ = true;
    if (thread_.joinable()) {
        const uint64_t one = 1;
        const ssize_t ignored = write(wake_fd_, &one, sizeof(one));
        (void)ignored;
        thread_.join();
    }
    for (int* fd : {&notify_fd_, &fan_fd_, &wake_fd_}) {
        if (*fd >= 0) close(*fd);
        *fd = -1;
    }
    watches_.clear();
    kernel_watch_ = false;
    backing_watch_ = false;
    SetFuseMonitorFlag(false);
    ReadFuseOperations(false);
    ReadAppOperations(false);
    if (!data_root_.empty()) unlink((data_root_ + "/monitor.enabled").c_str());
    { std::lock_guard<std::mutex> lock(mutex_); SaveHistoryLocked(); }
    metrics_.set_running(false);
    Publish();
    return Status();
}

bool MonitorService::SetupFanotify(std::string& error) {
    fan_fd_ = static_cast<int>(syscall(SYS_fanotify_init,
        FAN_CLASS_NOTIF | FAN_NONBLOCK | FAN_CLOEXEC, O_RDONLY | O_LARGEFILE | O_CLOEXEC));
    if (fan_fd_ < 0) { error = std::string("fanotify_init: ") + strerror(errno); return false; }
    std::string content;
    std::vector<core::procfs::MountInfoEntry> mounts;
    if (!ReadSmallFile("/proc/self/mountinfo", content, error) || !core::procfs::ParseMountInfo(content, mounts)) {
        error = "cannot inspect containing mounts for fanotify";
        return false;
    }
    std::set<std::string> marked;
    for (const auto& root : config_.roots()) {
        std::string mount;
        if (!core::procfs::FindContainingMount(mounts, root, mount)) { error = "no containing mount for " + root; return false; }
        if (!marked.insert(mount).second) continue;
        const uint64_t mask = FAN_OPEN | FAN_ACCESS | FAN_MODIFY | FAN_CLOSE_WRITE | FAN_CLOSE_NOWRITE;
        if (syscall(SYS_fanotify_mark, fan_fd_, FAN_MARK_ADD | FAN_MARK_MOUNT, mask, AT_FDCWD, mount.c_str()) < 0) {
            error = "fanotify_mark " + mount + ": " + strerror(errno);
            return false;
        }
    }
    return true;
}

bool MonitorService::AddTree(const std::string& path, unsigned depth) {
    if (stopping_) return false;
    if (depth > 128 || !core::IsExportPath(path, true)) {
        metrics_.set_watches_skipped(metrics_.watches_skipped() + 1);
        metrics_.set_last_error("monitor depth or path limit exceeded");
        return false;
    }
    for (const auto& watch : watches_) if (watch.second == path) return true;
    if (watches_.size() >= config_.max_watches()) {
        metrics_.set_watches_skipped(metrics_.watches_skipped() + 1);
        return false;
    }
    const int fd = OpenDirectory(path);
    if (fd < 0) { metrics_.set_last_error("cannot open monitored directory: " + path); return false; }
    const uint32_t names = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_ATTRIB;
    // Broad shared storage on Android FUSE generates continuous open/read storms under inotify;
    // per-app open/access operations are captured with exact app attribution by YGMonitor hooks.
    const uint32_t access = fan_fd_ >= 0 ? 0
        : (core::IsSharedStorageSubtree(path) ? (IN_MODIFY | IN_CLOSE_WRITE)
                                              : (IN_OPEN | IN_ACCESS | IN_MODIFY | IN_CLOSE_WRITE | IN_CLOSE_NOWRITE));
    const std::string descriptor = "/proc/self/fd/" + std::to_string(fd);
    const int wd = inotify_add_watch(notify_fd_, descriptor.c_str(), names | access | IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR);
    if (wd < 0 || watches_.count(wd)) {
        metrics_.set_last_error(wd < 0 ? std::string("inotify_add_watch: ") + strerror(errno) : "aliased monitor directory inode");
        close(fd);
        return false;
    }
    watches_[wd] = path;
    DIR* directory = fdopendir(fd); // takes ownership; O_CLOEXEC is preserved
    if (!directory) { close(fd); return false; }
    while (!stopping_) {
        const dirent* entry = readdir(directory);
        if (!entry) break;
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        const std::string child = path + "/" + entry->d_name;
        if (ShouldSkipPrivateUnderRoots(config_.roots(), child)) continue;
        struct stat st{};
        if (fstatat(dirfd(directory), entry->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode)) {
            AddTree(child, depth + 1);
        }
    }
    closedir(directory);
    return true;
}

bool MonitorService::AddBackingTree(const std::string& path, unsigned depth) {
    if (stopping_ || notify_fd_ < 0 || depth > 1 || !core::IsExportPath(path, true)) return false;
    for (const auto& watch : watches_) if (watch.second == path) return true;
    if (watches_.size() >= 256 || watches_.size() >= config_.max_watches()) return false;
    const int fd = OpenDirectory(path);
    if (fd < 0) return false;
    const uint32_t mask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
                          IN_DELETE_SELF | IN_MOVE_SELF | IN_ONLYDIR;
    const std::string descriptor = "/proc/self/fd/" + std::to_string(fd);
    const int wd = inotify_add_watch(notify_fd_, descriptor.c_str(), mask);
    if (wd < 0 || watches_.count(wd)) {
        close(fd);
        return false;
    }
    watches_[wd] = path;
    if (depth >= 1) {
        close(fd);
        return true;
    }
    DIR* directory = fdopendir(fd);
    if (!directory) { close(fd); return false; }
    while (!stopping_) {
        const dirent* entry = readdir(directory);
        if (!entry) break;
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..") ||
            !strcmp(entry->d_name, "Android")) continue;
        const std::string child = path + "/" + entry->d_name;
        struct stat st{};
        if (fstatat(dirfd(directory), entry->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && S_ISDIR(st.st_mode)) {
            AddBackingTree(child, depth + 1);
        }
    }
    closedir(directory);
    return true;
}

void MonitorService::RemoveTree(const std::string& path) {
    for (auto it = watches_.begin(); it != watches_.end();) {
        if (core::MonitorContains(path, it->second)) {
            inotify_rm_watch(notify_fd_, it->first);
            it = watches_.erase(it);
        } else ++it;
    }
}

void MonitorService::Record(const std::string& path, pkg::MonitorKind kind, pkg::MonitorBackend backend,
                            bool directory, uint32_t cookie, int32_t pid) {
    pkg::MonitorRecord record;
    record.set_timestamp_ms(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    record.set_path(path);
    record.set_kind(kind);
    record.set_backend(backend);
    record.set_directory(directory);
    record.set_move_cookie(cookie);
    record.set_pid(pid > 0 ? pid : 0);
    record.set_uid(-1);
    if (pid > 0) {
        core::procfs::ProcessIdentity before, after;
        if (ReadProcessIdentity(pid, before) && ReadProcessIdentity(pid, after) && before.Matches(after)) {
            const std::string proc_package = before.command.substr(0, before.command.find(':'));
            const bool valid_package = core::ValidatePackageName(proc_package).empty();
            if (valid_package &&
                ShouldSkipPrivateUnderRoots(config_.roots(), path, std::string(), proc_package)) {
                return;
            }
            record.set_uid(before.uid);
            record.set_process_starttime(before.starttime);
            if (valid_package) record.set_package_name(proc_package);
            record.set_command(before.command.substr(0, 256));
        }
    }
    // A procfs sample cannot establish pid identity at the earlier event timestamp.
    record.set_attribution_verified(false);
    std::lock_guard<std::mutex> lock(mutex_);
    const auto cutoff = RetentionCutoffMs(config_.retention());
    if (cutoff) {
        const auto removed = history_.PruneBefore(cutoff);
        if (removed) {
            metrics_.set_records_evicted(metrics_.records_evicted() + removed);
            history_dirty_ = true;
        }
    }
    if (history_.Append(std::move(record))) metrics_.set_records_evicted(metrics_.records_evicted() + 1);
    history_dirty_ = true;
}

void MonitorService::ReadInotify() {
    alignas(inotify_event) char buffer[64 * 1024];
    for (int batch = 0; batch < 8 && !stopping_; ++batch) {
        const ssize_t count = read(notify_fd_, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        for (size_t offset = 0; offset < static_cast<size_t>(count);) {
            const auto* event = reinterpret_cast<const inotify_event*>(buffer + offset);
            offset += sizeof(inotify_event) + event->len;
            metrics_.set_events_received(metrics_.events_received() + 1);
            if (event->mask & IN_Q_OVERFLOW) {
                metrics_.set_kernel_overflows(metrics_.kernel_overflows() + 1);
                const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                if (last_overflow_ms_ == 0 || now_ms - last_overflow_ms_ >= 10000) {
                    last_overflow_ms_ = now_ms;
                    Record("", pkg::MONITOR_OVERFLOW, pkg::MONITOR_BACKEND_INOTIFY, false);
                }
                continue;
            }
            const auto it = watches_.find(event->wd);
            if (it == watches_.end()) continue;
            const std::string directory = it->second;
            if (event->mask & IN_IGNORED) { watches_.erase(it); continue; }
            if (event->mask & (IN_MOVE_SELF | IN_DELETE_SELF)) {
                Record(directory, pkg::MONITOR_ROOT_LOST, pkg::MONITOR_BACKEND_INOTIFY, true);
                RemoveTree(directory);
                continue;
            }
            const bool is_dir = (event->mask & IN_ISDIR) != 0;
            const std::string path = event->len ? directory + "/" + event->name : directory;
            if (!core::IsExportPath(path, true) || ShouldSkipPrivateUnderRoots(config_.roots(), path)) {
                metrics_.set_events_ignored(metrics_.events_ignored() + 1);
                continue;
            }
            for (const auto& item : kNames) if (event->mask & item.first) {
                Record(path, item.second, pkg::MONITOR_BACKEND_INOTIFY, is_dir, event->cookie);
            }
            // Directory reads are generated by watch discovery itself.
            if (!is_dir) for (const auto& item : kAccess) if (event->mask & item.first) {
                Record(path, item.second, pkg::MONITOR_BACKEND_INOTIFY, false);
            }
            if (is_dir && (event->mask & (IN_DELETE | IN_MOVED_FROM))) RemoveTree(path);
            if (is_dir && (event->mask & (IN_CREATE | IN_MOVED_TO))) {
                AddTree(path, 0);
                Record(path, pkg::MONITOR_COVERAGE_GAP, pkg::MONITOR_BACKEND_INOTIFY, true);
            }
        }
    }
}

void MonitorService::ReadBackingInotify() {
    alignas(inotify_event) char buffer[64 * 1024];
    for (int batch = 0; batch < 8 && !stopping_; ++batch) {
        const ssize_t count = read(notify_fd_, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        for (size_t offset = 0; offset < static_cast<size_t>(count);) {
            const auto* event = reinterpret_cast<const inotify_event*>(buffer + offset);
            offset += sizeof(inotify_event) + event->len;
            if (event->mask & IN_Q_OVERFLOW) {
                metrics_.set_kernel_overflows(metrics_.kernel_overflows() + 1);
                continue;
            }
            const auto it = watches_.find(event->wd);
            if (it == watches_.end()) continue;
            const std::string backing_dir = it->second;
            if (event->mask & IN_IGNORED) { watches_.erase(it); continue; }
            if (event->mask & (IN_MOVE_SELF | IN_DELETE_SELF)) {
                RemoveTree(backing_dir);
                continue;
            }
            const bool is_dir = (event->mask & IN_ISDIR) != 0;
            const std::string backing_path = event->len ? backing_dir + "/" + event->name : backing_dir;
            const std::string public_path = BackingToSharedStorage(backing_path);
            if (public_path.empty() || !core::IsExportPath(public_path, true) ||
                ShouldSkipPrivateUnderRoots(config_.roots(), public_path)) {
                continue;
            }
            if (is_dir && (event->mask & (IN_DELETE | IN_MOVED_FROM))) RemoveTree(backing_path);
            if (is_dir && (event->mask & (IN_CREATE | IN_MOVED_TO))) {
                bool is_root_child = false;
                for (const auto& root : config_.roots()) {
                    if (SharedStorageToBacking(root) == backing_dir) {
                        is_root_child = true;
                        break;
                    }
                }
                if (is_root_child && (!event->len || strcmp(event->name, "Android") != 0)) {
                    AddBackingTree(backing_path, 1);
                }
            }
            for (const auto& item : kNames) {
                if (!(event->mask & item.first)) continue;
                std::string op_group = "open";
                if (item.second == pkg::MONITOR_CREATE) op_group = is_dir ? "mkdir" : "create";
                else if (item.second == pkg::MONITOR_DELETE) op_group = "delete";
                else if (item.second == pkg::MONITOR_MOVED_FROM || item.second == pkg::MONITOR_MOVED_TO) op_group = "rename";
                if (IsRecentPathEvent(now_ms, op_group, public_path)) continue;
                metrics_.set_events_received(metrics_.events_received() + 1);
                Record(public_path, item.second, pkg::MONITOR_BACKEND_INOTIFY, is_dir, event->cookie);
            }
        }
    }
}

void MonitorService::ReadFanotify() {
    alignas(fanotify_event_metadata) char buffer[64 * 1024];
    for (int batch = 0; batch < 8 && !stopping_; ++batch) {
        ssize_t count = read(fan_fd_, buffer, sizeof(buffer));
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) break;
        auto* event = reinterpret_cast<fanotify_event_metadata*>(buffer);
        while (FAN_EVENT_OK(event, count)) {
            metrics_.set_events_received(metrics_.events_received() + 1);
            const int fd = event->fd;
            if (event->mask & FAN_Q_OVERFLOW) {
                metrics_.set_kernel_overflows(metrics_.kernel_overflows() + 1);
                Record("", pkg::MONITOR_OVERFLOW, pkg::MONITOR_BACKEND_FANOTIFY, false);
            } else if (fd >= 0 && event->vers == FANOTIFY_METADATA_VERSION && event->pid != getpid()) {
                char path_buffer[4096];
                const std::string link = "/proc/self/fd/" + std::to_string(fd);
                const ssize_t length = readlink(link.c_str(), path_buffer, sizeof(path_buffer));
                if (length > 0 && length < static_cast<ssize_t>(sizeof(path_buffer))) {
                    const std::string path(path_buffer, static_cast<size_t>(length));
                    bool matches = false;
                    for (const auto& root : config_.roots()) if (core::MonitorContains(root, path)) matches = true;
                    if (matches && core::IsExportPath(path, true) &&
                        !ShouldSkipPrivateUnderRoots(config_.roots(), path)) {
                        struct stat st{};
                        const bool directory = fstat(fd, &st) == 0 && S_ISDIR(st.st_mode);
                        for (const auto& item : kAccess) if (event->mask & item.first) {
                            Record(path, item.second, pkg::MONITOR_BACKEND_FANOTIFY, directory, 0, event->pid);
                        }
                    } else metrics_.set_events_ignored(metrics_.events_ignored() + 1);
                }
            } else metrics_.set_events_ignored(metrics_.events_ignored() + 1);
            if (fd >= 0) close(fd); // every delivered fanotify fd must be closed, even filtered events
            event = FAN_EVENT_NEXT(event, count);
        }
    }
}

void MonitorService::Run() {
    auto last_retry = std::chrono::steady_clock::now();
    auto last_save = last_retry;
    while (!stopping_) {
        if (kernel_watch_) {
            pollfd fds[] = {{notify_fd_, POLLIN, 0}, {fan_fd_, POLLIN, 0}, {wake_fd_, POLLIN, 0}};
            const int ready = poll(fds, 3, 250);
            if (stopping_) break;
            if (ready < 0 && errno != EINTR) { metrics_.set_last_error("monitor poll failed"); break; }
            if (fds[0].revents & POLLIN) ReadInotify();
            if (fan_fd_ >= 0 && (fds[1].revents & POLLIN)) ReadFanotify();
        } else if (backing_watch_ && notify_fd_ >= 0) {
            pollfd fds[] = {{notify_fd_, POLLIN, 0}, {wake_fd_, POLLIN, 0}};
            const int ready = poll(fds, 2, 500);
            if (stopping_) break;
            if (ready < 0 && errno != EINTR) { metrics_.set_last_error("monitor poll failed"); break; }
            if (fds[0].revents & POLLIN) {
                ReadFuseOperations();
                ReadAppOperations();
                ReadBackingInotify();
            }
        } else {
            pollfd wake = {wake_fd_, POLLIN, 0};
            const int ready = poll(&wake, 1, 500);
            if (stopping_) break;
            if (ready < 0 && errno != EINTR) { metrics_.set_last_error("monitor poll failed"); break; }
        }
        const auto now = std::chrono::steady_clock::now();
        if (!kernel_watch_ || now - last_retry >= std::chrono::seconds(1)) {
            ReadFuseOperations();
            ReadAppOperations();
            if (now - last_save >= std::chrono::seconds(5)) {
                std::lock_guard<std::mutex> lock(mutex_);
                const auto cutoff = RetentionCutoffMs(config_.retention());
                if (cutoff) {
                    const auto removed = history_.PruneBefore(cutoff);
                    if (removed) {
                        metrics_.set_records_evicted(metrics_.records_evicted() + removed);
                        history_dirty_ = true;
                    }
                }
                SaveHistoryLocked();
                last_save = now;
            }
            if (kernel_watch_) {
                for (const auto& root : config_.roots()) {
                    bool found = false;
                    for (const auto& watch : watches_) if (watch.second == root) found = true;
                    if (!found && AddTree(root, 0)) {
                        metrics_.set_watch_rebuilds(metrics_.watch_rebuilds() + 1);
                        Record(root, pkg::MONITOR_COVERAGE_GAP, pkg::MONITOR_BACKEND_INOTIFY, true);
                    }
                }
            }
            last_retry = now;
        }
        Publish();
    }
    metrics_.set_running(false);
    Publish();
}

void MonitorService::ReadAppOperations(bool enabled) {
    // The injected module uses this fixed root. Test/alternate services must not drain its queues.
    if (data_root_ != "/data/adb/storage-isolation") return;
    DIR* proc = opendir("/proc");
    if (!proc) return;
    size_t inspected = 0;
    while (const auto* entry = readdir(proc)) {
        char* end = nullptr;
        const long pid = strtol(entry->d_name, &end, 10);
        if (!*entry->d_name || *end || pid <= 0 || pid > INT32_MAX) continue;
        core::procfs::ProcessIdentity identity;
        if (!ReadProcessIdentity(pid, identity) || identity.uid < 0 || identity.uid % 100000 < 10000 || identity.uid % 100000 >= 20000) continue;
        if (++inspected > 4096) break;
        const std::string package = identity.command.substr(0, identity.command.find(':'));
        if (!core::ValidatePackageName(package).empty()) continue;
        const std::string cache = "/data/user/" + std::to_string(identity.uid / 100000) + "/" + package + "/cache";
        const int dir = OpenDirectory(cache);
        if (dir < 0) continue;
        const auto name = "yg-monitor-" + std::to_string(pid) + ".bin";
        const int fd = openat(dir, name.c_str(), O_RDWR | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        close(dir);
        if (fd < 0) continue;
        struct stat st{};
        if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != static_cast<uid_t>(identity.uid) ||
            st.st_nlink != 1 || (st.st_mode & 0077) || st.st_size > static_cast<off_t>(sizeof(AppOperation) * 512) ||
            flock(fd, LOCK_EX | LOCK_NB) < 0) { close(fd); continue; }
        AppOperation packet;
        for (int batch = 0; batch < 512; ++batch) {
            if (read(fd, &packet, sizeof(packet)) != sizeof(packet)) break;
            if (packet.magic != 0x59474d31 || packet.size != sizeof(packet) || packet.starttime != identity.starttime ||
                packet.timestamp_ms < session_start_ms_ || packet.error < 0 || packet.error > 4095 || (packet.flags & ~7u) ||
                ((packet.flags & 1) ? packet.error != 0 : packet.error == 0) ||
                !memchr(packet.path, 0, sizeof(packet.path)) || !memchr(packet.target, 0, sizeof(packet.target)) ||
                !memchr(packet.resolved, 0, sizeof(packet.resolved)) || !memchr(packet.operation, 0, sizeof(packet.operation))) continue;
            const std::string path = packet.path, target = packet.target, resolved = packet.resolved, operation = packet.operation;
            const std::string public_root = "/storage/emulated/" + std::to_string(identity.uid / 100000);
            const bool provider = IsProviderOperation(operation);
            if (provider) {
                if (!IsProviderUri(path) || !core::IsSafeProviderTarget(target)) continue;
            } else if (!core::IsExportPath(path, true) || !core::MonitorContains(public_root, path) ||
                       (!target.empty() && (!core::IsExportPath(target, true) ||
                                            !core::MonitorContains(public_root, target)))) {
                continue;
            }
            const std::string backing = core::IsolationDirFor(data_root_, StoredPolicy(data_root_, identity.uid / 100000, package));
            if (!resolved.empty() && (!core::IsExportPath(resolved, true) || !core::MonitorContains(backing, resolved))) continue;
            const std::set<std::string> valid{"open", "open(create)", "openat", "openat(create)",
                "mkdir", "mkdirat", "unlink", "unlinkat", "rename", "renameat",
                "media_query", "media_type", "media_insert", "media_update", "media_open", "media_delete",
                "download_query", "download_type", "download_insert", "download_update",
                "download_open", "download_delete", "external_query", "external_type", "external_insert",
                "external_update", "external_open", "external_delete", "provider_batch"};
            if (!valid.count(operation)) continue;
            bool matches = provider;
            for (const auto& root : config_.roots()) if (!matches && (core::MonitorContains(root, path) ||
                (!target.empty() && core::MonitorContains(root, target)) ||
                (!resolved.empty() && core::MonitorContains(root, resolved)))) matches = true;
            if (!matches) continue;
            if (!provider && ShouldSkipPrivateUnderRoots(config_.roots(), path, target, package)) continue;
            if (!provider && IsDuplicateRecentEvent(identity.uid, packet.timestamp_ms, operation, path, target, false)) {
                continue;
            }
            if (!provider) {
                IsDuplicateRecentEvent(identity.uid, packet.timestamp_ms, operation, path, target, true);
            }
            core::procfs::ProcessIdentity after;
            if (!ReadProcessIdentity(pid, after) || !identity.Matches(after)) break;
            pkg::MonitorRecord record;
            record.set_timestamp_ms(packet.timestamp_ms);
            record.set_path(path);
            record.set_target_path(target);
            record.set_resolved_path(resolved);
            record.set_operation(operation);
            record.set_operation_succeeded(packet.flags & 1);
            record.set_isolated(packet.flags & 2);
            record.set_directory(packet.flags & 4);
            record.set_result_errno(packet.error);
            record.set_pid(pid);
            record.set_uid(identity.uid);
            record.set_process_starttime(identity.starttime);
            record.set_package_name(package);
            record.set_command(identity.command.substr(0, 256));
            // App-owned instrumentation is attributed to its owner, not a tamper-proof kernel audit.
            record.set_attribution_verified(false);
            record.set_kind(operation.find("mkdir") == 0 ||
                    operation.find("insert") != std::string::npos ||
                    operation.find("update") != std::string::npos
                ? pkg::MONITOR_CREATE
                : operation.find("unlink") == 0 || operation == "external_delete" ? pkg::MONITOR_DELETE
                : operation.find("rename") == 0 ? pkg::MONITOR_MOVED_TO
                : pkg::MONITOR_OPEN);
            std::lock_guard<std::mutex> lock(mutex_);
            if (history_.Append(std::move(record))) metrics_.set_records_evicted(metrics_.records_evicted() + 1);
            history_dirty_ = true;
            metrics_.set_events_received(metrics_.events_received() + 1);
        }
        if (ftruncate(fd, 0) < 0) metrics_.set_last_error("cannot drain app operation queue");
        if (fchmod(fd, enabled ? 0600 : 0400) < 0) metrics_.set_last_error("cannot update app capture state");
        flock(fd, LOCK_UN);
        close(fd);
    }
    closedir(proc);
}

void MonitorService::SetFuseMonitorFlag(bool enabled) {
    if (data_root_ != "/data/adb/storage-isolation") return;
    static constexpr const char* kMediaProviders[] = {
        "com.android.providers.media.module",
        "com.google.android.providers.media.module",
    };
    for (const char* pkg_name : kMediaProviders) {
        const std::string cache = std::string("/data/user/0/") + pkg_name + "/cache";
        const int dir = OpenDirectory(cache);
        if (dir < 0) continue;
        if (enabled) {
            struct stat dir_st{};
            const bool have_dir_st = fstat(dir, &dir_st) == 0;
            const int fd = openat(dir, "yg-fuse-monitor.enabled",
                                  O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0644);
            if (fd >= 0) {
                if (have_dir_st) {
                    const int ignored = fchown(fd, dir_st.st_uid, dir_st.st_gid);
                    (void)ignored;
                }
                const int ignored_chmod = fchmod(fd, 0644);
                (void)ignored_chmod;
                close(fd);
            }
        } else {
            unlinkat(dir, "yg-fuse-monitor.enabled", 0);
        }
        close(dir);
    }
}

std::string MonitorService::ResolvePackageForUid(int32_t uid) {
    if (uid < 0) return {};
    if (uid == 0) return "root";
    const int32_t app_id = uid % 100000;
    if (app_id == 1000) return "android";
    if (app_id == 2000) return "shell";
    if (app_id < 1000) return {};
    const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (uid_package_cache_.empty() || now_ms - uid_cache_loaded_ms_ > 30000) {
        std::ifstream input("/data/system/packages.list");
        if (input.is_open()) {
            uid_package_cache_.clear();
            std::string line;
            while (std::getline(input, line)) {
                std::istringstream iss(line);
                std::string pkg_name;
                int32_t pkg_uid = -1;
                if ((iss >> pkg_name >> pkg_uid) && pkg_uid >= 1000 &&
                    core::ValidatePackageName(pkg_name).empty()) {
                    uid_package_cache_.emplace(pkg_uid % 100000, std::move(pkg_name));
                }
            }
            uid_cache_loaded_ms_ = now_ms;
        }
    }
    const auto it = uid_package_cache_.find(app_id);
    if (it != uid_package_cache_.end()) return it->second;
    return {};
}

bool MonitorService::IsDuplicateRecentEvent(int32_t uid, int64_t timestamp_ms,
                                            const std::string& operation,
                                            const std::string& path,
                                            const std::string& target,
                                            bool record_entry) {
    std::string group = "open";
    if (operation.find("mkdir") == 0) group = "mkdir";
    else if (operation.find("unlink") == 0 || operation.find("rmdir") == 0) group = "delete";
    else if (operation.find("rename") == 0) group = "rename";
    else if (operation.find("create") != std::string::npos) group = "create";

    while (!recent_fuse_events_.empty() &&
           (recent_fuse_events_.size() > 256 ||
            timestamp_ms - recent_fuse_events_.front().timestamp_ms > 1000)) {
        recent_fuse_events_.pop_front();
    }
    if (!record_entry) {
        for (const auto& entry : recent_fuse_events_) {
            if (entry.uid == uid && entry.path == path && entry.target == target &&
                std::abs(timestamp_ms - entry.timestamp_ms) <= 350 &&
                (entry.op_group == group ||
                 (entry.op_group == "create" && group == "open") ||
                 (entry.op_group == "open" && group == "create"))) {
                return true;
            }
        }
        return false;
    }
    recent_fuse_events_.push_back({uid, timestamp_ms, std::move(group), path, target});
    return false;
}

bool MonitorService::IsRecentPathEvent(int64_t timestamp_ms,
                                       const std::string& op_group,
                                       const std::string& path) {
    for (const auto& entry : recent_fuse_events_) {
        if ((entry.path == path || entry.target == path) &&
            std::abs(timestamp_ms - entry.timestamp_ms) <= 600 &&
            (entry.op_group == op_group ||
             (entry.op_group == "create" && op_group == "open") ||
             (entry.op_group == "open" && op_group == "create"))) {
            return true;
        }
    }
    return false;
}

void MonitorService::ReadFuseOperations(bool enabled) {
    if (data_root_ != "/data/adb/storage-isolation") return;
    static constexpr const char* kMediaProviders[] = {
        "com.android.providers.media.module",
        "com.google.android.providers.media.module",
    };
    static const std::set<std::string> kValidOps{
        "open", "open(create)", "mkdir", "unlink", "rmdir", "rename"
    };
    for (const char* mp_pkg : kMediaProviders) {
        const std::string cache = std::string("/data/user/0/") + mp_pkg + "/cache";
        const int dir = OpenDirectory(cache);
        if (dir < 0) continue;
        struct stat dir_st{};
        const bool have_dir_st = fstat(dir, &dir_st) == 0;
        const int fd = openat(dir, "yg-fuse-monitor.bin",
                              O_RDWR | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        close(dir);
        if (fd < 0) continue;
        struct stat st{};
        if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) ||
            (have_dir_st && st.st_uid != dir_st.st_uid) ||
            st.st_nlink != 1 || (st.st_mode & 0077) ||
            st.st_size > static_cast<off_t>(sizeof(FuseOperation) * 512) ||
            flock(fd, LOCK_EX | LOCK_NB) < 0) {
            close(fd);
            continue;
        }
        if (enabled) {
            FuseOperation packet;
            for (int batch = 0; batch < 512; ++batch) {
                if (read(fd, &packet, sizeof(packet)) != sizeof(packet)) break;
                const int32_t min_uid = config_.include_system_processes() ? 0 : 1000;
                if (packet.magic != 0x59474631 || packet.size != sizeof(packet) ||
                    packet.uid < min_uid || packet.timestamp_ms < session_start_ms_ ||
                    packet.error < 0 || packet.error > 4095 || (packet.flags & ~5u) ||
                    ((packet.flags & 1) ? packet.error != 0 : packet.error == 0) ||
                    !memchr(packet.path, 0, sizeof(packet.path)) ||
                    !memchr(packet.target, 0, sizeof(packet.target)) ||
                    !memchr(packet.operation, 0, sizeof(packet.operation))) {
                    continue;
                }
                const std::string path = packet.path;
                const std::string target = packet.target;
                const std::string operation = packet.operation;
                if (!kValidOps.count(operation)) continue;
                const std::string public_root =
                    "/storage/emulated/" + std::to_string(packet.uid / 100000);
                if (!core::IsExportPath(path, true) ||
                    !core::MonitorContains(public_root, path) ||
                    (!target.empty() && (!core::IsExportPath(target, true) ||
                                         !core::MonitorContains(public_root, target)))) {
                    continue;
                }
                bool matches = false;
                for (const auto& root : config_.roots()) {
                    if (core::MonitorContains(root, path) ||
                        (!target.empty() && core::MonitorContains(root, target))) {
                        matches = true;
                        break;
                    }
                }
                if (!matches) continue;

                std::string package;
                std::string command;
                uint64_t starttime = 0;
                if (packet.pid > 0) {
                    core::procfs::ProcessIdentity proc_id;
                    if (ReadProcessIdentity(packet.pid, proc_id) && proc_id.uid == packet.uid) {
                        command = proc_id.command.substr(0, 256);
                        starttime = proc_id.starttime;
                        const std::string candidate =
                            proc_id.command.substr(0, proc_id.command.find(':'));
                        if (core::ValidatePackageName(candidate).empty()) {
                            package = candidate;
                        }
                    }
                }
                if (package.empty()) {
                    package = ResolvePackageForUid(packet.uid);
                }
                if (!config_.include_system_processes() && package.empty()) continue;
                if (package.empty() && command.empty()) {
                    command = "uid:" + std::to_string(packet.uid);
                }
                if (ShouldSkipPrivateUnderRoots(config_.roots(), path, target, package)) continue;

                IsDuplicateRecentEvent(packet.uid, packet.timestamp_ms, operation,
                                       path, target, true);

                pkg::MonitorRecord record;
                record.set_timestamp_ms(packet.timestamp_ms);
                record.set_path(path);
                record.set_target_path(target);
                record.set_operation(operation);
                record.set_operation_succeeded(packet.flags & 1);
                record.set_isolated(false);
                record.set_directory(packet.flags & 4);
                record.set_result_errno(packet.error);
                record.set_pid(packet.pid);
                record.set_uid(packet.uid);
                record.set_process_starttime(starttime);
                record.set_package_name(package);
                record.set_command(command.empty() ? package : command);
                record.set_attribution_verified(true);
                record.set_kind(
                    operation == "mkdir" || operation == "open(create)"
                        ? pkg::MONITOR_CREATE
                        : operation == "unlink" || operation == "rmdir"
                            ? pkg::MONITOR_DELETE
                            : operation == "rename"
                                ? pkg::MONITOR_MOVED_TO
                                : pkg::MONITOR_OPEN);
                std::lock_guard<std::mutex> lock(mutex_);
                if (history_.Append(std::move(record))) {
                    metrics_.set_records_evicted(metrics_.records_evicted() + 1);
                }
                history_dirty_ = true;
                metrics_.set_events_received(metrics_.events_received() + 1);
            }
        }
        if (ftruncate(fd, 0) < 0) {
            metrics_.set_last_error("cannot drain fuse operation queue");
        }
        flock(fd, LOCK_UN);
        close(fd);
    }
}
}  // namespace posix
}  // namespace yg
