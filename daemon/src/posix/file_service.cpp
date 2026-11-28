// SPDX-License-Identifier: Apache-2.0
#include "posix/file_service.h"
#include "posix/policy_store.h"
#include "posix/paths.h"
#include "core/export_rules.h"
#include "core/protocol.h"
#include "core/monitor.h"
#include <dirent.h>
#include <fcntl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <linux/fs.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <system_error>

namespace yg { namespace posix {
namespace pkg = storage_isolation::v1;
namespace {
class Fd {
public:
    explicit Fd(int value = -1) : value(value) {}
    ~Fd() { if (value >= 0) close(value); }
    Fd(const Fd&) = delete;
    int value;
};
int Directory(const std::string& raw_path) {
    std::string path = raw_path;
    static constexpr const char kUserZero[] = "/data/user/0/";
    if (path.rfind(kUserZero, 0) == 0) {
        struct stat st{};
        if (lstat("/data/user/0", &st) == 0 && S_ISLNK(st.st_mode)) {
            path = std::string("/data/data/") + path.substr(sizeof(kUserZero) - 1);
        }
    } else if (path == "/data/user/0") {
        struct stat st{};
        if (lstat("/data/user/0", &st) == 0 && S_ISLNK(st.st_mode)) {
            path = "/data/data";
        }
    }
    int fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    size_t start = 1;
    while (fd >= 0 && start < path.size()) {
        const size_t end = path.find('/', start);
        const auto part = path.substr(start, end - start);
        const int next = openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
        close(fd); fd = next;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return fd;
}
std::string Parent(const std::string& path) { return path.substr(0, path.rfind('/')); }
std::string Name(const std::string& path) { return path.substr(path.rfind('/') + 1); }
std::string Error(const char* what) { return std::string(what) + ": " + strerror(errno); }
std::string PublicRoot(int user) {
    const auto id = std::to_string(user);
    const auto standard = "/storage/emulated/" + id;
    Fd available(Directory(standard));
    if (available.value >= 0) return standard;
    const auto per_user = "/mnt/user/" + id + "/emulated/" + id;
    Fd alternate(Directory(per_user));
    return alternate.value >= 0 ? per_user : standard;
}
bool Same(const struct stat& a, const struct stat& b) {
    return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_mode == b.st_mode && a.st_uid == b.st_uid &&
        a.st_size == b.st_size && a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
        a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}
struct Tree {
    std::map<std::string, struct stat> entries;
    uint64_t bytes = 0, files = 0, directories = 0;
    bool truncated = false;
};
bool Scan(int parent, const std::string& name, const std::string& relative, unsigned depth, Tree& tree, std::string& error,
          bool analysis = false) {
    if (depth > 64 || tree.entries.size() >= 10000) {
        if (analysis) { tree.truncated = true; return true; }
        error = "file tree exceeds 10000 entries or 64 levels"; return false;
    }
    struct stat st{};
    if (fstatat(parent, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) { error = Error("cannot inspect source"); return false; }
    if (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode)) {
        if (analysis && S_ISLNK(st.st_mode)) return true;
        error = "symbolic links and special files cannot be changed recursively"; return false;
    }
    tree.entries[relative] = st;
    if (S_ISREG(st.st_mode)) { tree.bytes += st.st_size > 0 ? st.st_size : 0; ++tree.files; return true; }
    ++tree.directories;
    Fd fd(openat(parent, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    struct stat pinned{};
    if (fd.value < 0 || fstat(fd.value, &pinned) < 0 || !Same(st, pinned)) { error = "source directory changed"; return false; }
    DIR* dir = fdopendir(dup(fd.value));
    if (!dir) { error = Error("cannot enumerate source"); return false; }
    bool ok = true;
    while (const auto* item = readdir(dir)) {
        const std::string child = item->d_name;
        if (child == "." || child == "..") continue;
        if (!Scan(fd.value, child, relative.empty() ? child : relative + "/" + child, depth + 1, tree, error, analysis)) { ok = false; break; }
        if (tree.truncated) break;
    }
    closedir(dir);
    return ok;
}
bool Equal(const Tree& a, const Tree& b) {
    if (a.entries.size() != b.entries.size()) return false;
    for (const auto& entry : a.entries) {
        const auto it = b.entries.find(entry.first);
        if (it == b.entries.end() || !Same(entry.second, it->second)) return false;
    }
    return true;
}
bool RemoveTree(int parent, const std::string& name) {
    struct stat st{};
    if (fstatat(parent, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return unlinkat(parent, name.c_str(), 0) == 0;
    Fd fd(openat(parent, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (fd.value < 0) return false;
    DIR* dir = fdopendir(dup(fd.value));
    if (!dir) return false;
    bool ok = true;
    while (const auto* item = readdir(dir)) {
        if (!strcmp(item->d_name, ".") || !strcmp(item->d_name, "..")) continue;
        if (!RemoveTree(fd.value, item->d_name)) { ok = false; break; }
    }
    closedir(dir);
    return ok && unlinkat(parent, name.c_str(), AT_REMOVEDIR) == 0;
}
std::string Token();
int BackingDirectory(int from) {
    // Android FUSE rejects RENAME_NOREPLACE. Verify the backing alias with a fresh nonce,
    // then perform the same non-overwriting atomic syscall there; never fall back to rename().
    char link[4096];
    const auto fd_path = "/proc/self/fd/" + std::to_string(from);
    const ssize_t length = readlink(fd_path.c_str(), link, sizeof(link) - 1);
    if (length <= 0) return -1;
    link[length] = 0;
    const std::string parent = link;
    std::string user, suffix;
    if (!SplitEmulatedPath(parent, user, suffix)) return -1;
    const auto nonce = Token();
    if (nonce.empty()) return -1;
    const auto probe = ".yg-map-" + nonce;
    Fd file(openat(from, probe.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (file.value < 0) return -1;
    if (write(file.value, nonce.data(), nonce.size()) != static_cast<ssize_t>(nonce.size()) || fsync(file.value) < 0) {
        unlinkat(from, probe.c_str(), 0); return -1;
    }
    std::vector<std::string> roots{"/data/media/" + user};
    Fd expand(Directory("/mnt/expand"));
    DIR* volumes = expand.value < 0 ? nullptr : fdopendir(dup(expand.value));
    if (volumes) {
        while (const auto* entry = readdir(volumes)) {
            const std::string name = entry->d_name;
            if (name.size() < 8 || name.size() > 64 || name.find_first_not_of("0123456789abcdefABCDEF-") != std::string::npos) continue;
            if (roots.size() >= 32) break;
            roots.push_back("/mnt/expand/" + name + "/media/" + user);
        }
        closedir(volumes);
    }
    int matched = -1;
    for (const auto& root : roots) {
        Fd backing(Directory(root + suffix));
        if (backing.value < 0) continue;
        Fd mirror(openat(backing.value, probe.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
        struct stat st{};
        char value[32];
        if (mirror.value < 0 || fstat(mirror.value, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size != 32 ||
            read(mirror.value, value, sizeof(value)) != sizeof(value) || memcmp(value, nonce.data(), sizeof(value))) continue;
        matched = dup(backing.value);
        break;
    }
    unlinkat(from, probe.c_str(), 0);
    return matched;
}
bool RenameNew(int from, const std::string& source, int to, const std::string& target) {
    if (syscall(SYS_renameat2, from, source.c_str(), to, target.c_str(), RENAME_NOREPLACE) == 0) return true;
    if (errno != EINVAL && errno != EOPNOTSUPP && errno != ENOSYS) return false;
    Fd backing_from(BackingDirectory(from));
    Fd backing_to(BackingDirectory(to));
    if (backing_from.value < 0 || backing_to.value < 0) { errno = EOPNOTSUPP; return false; }
    return syscall(SYS_renameat2, backing_from.value, source.c_str(), backing_to.value, target.c_str(), RENAME_NOREPLACE) == 0;
}
std::string Token() {
    unsigned char bytes[16];
    if (getrandom(bytes, sizeof(bytes), 0) != sizeof(bytes)) return {};
    static const char hex[] = "0123456789abcdef";
    std::string token;
    for (unsigned char byte : bytes) { token += hex[byte >> 4]; token += hex[byte & 15]; }
    return token;
}
struct Job {
    pkg::ManagerFileMutation request;
    pkg::ManagerFilePlan result;
    Tree source;
    std::string source_path, target_path;
    struct stat source_parent{}, target_parent{};
    std::chrono::steady_clock::time_point created = std::chrono::steady_clock::now();
};
class FileService {
public:
    explicit FileService(std::string root) : root_(std::move(root)) { Recover(); }
    ~FileService() { cancel_ = true; if (worker_.joinable()) worker_.join(); }
    pkg::ManagerFilePlan Preview(const pkg::ManagerFileMutation& request) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!request.preview_token().empty()) return Find(request.preview_token());
        pkg::ManagerFilePlan bad;
        if (request.action() < pkg::MANAGER_FILE_ACTION_COPY || request.action() > pkg::MANAGER_FILE_ACTION_MKDIR) { bad.set_error("invalid file action"); return bad; }
        if (jobs_.size() >= 16) {
            for (auto it = jobs_.begin(); it != jobs_.end();) {
                if (!it->second.result.running()) it = jobs_.erase(it); else ++it;
            }
        }
        Job job;
        job.request = request;
        std::string base, relative, error;
        const bool mkdir = request.action() == pkg::MANAGER_FILE_ACTION_MKDIR;
        if (!mkdir) {
            if (!ResolveManagerFile(root_, request.source(), false, base, relative, error) || relative.empty()) {
                bad.set_error(error.empty() ? "storage root cannot be changed" : error); return bad;
            }
            job.source_path = base + "/" + relative;
            Fd parent(Directory(Parent(job.source_path)));
            if (parent.value < 0 || fstat(parent.value, &job.source_parent) < 0 ||
                !Scan(parent.value, Name(job.source_path), "", 0, job.source, error)) {
                bad.set_error(error.empty() ? "source is unavailable" : error); return bad;
            }
            if (request.action() == pkg::MANAGER_FILE_ACTION_DELETE || request.action() == pkg::MANAGER_FILE_ACTION_MOVE) {
                std::string write_base, write_relative;
                if (!ResolveManagerFile(root_, request.source(), true, write_base, write_relative, error)) { bad.set_error(error); return bad; }
            }
        }
        if (request.action() != pkg::MANAGER_FILE_ACTION_DELETE) {
            if (!ResolveManagerFile(root_, request.target(), true, base, relative, error) || relative.empty()) {
                bad.set_error(error.empty() ? "target name is required" : error); return bad;
            }
            job.target_path = base + "/" + relative;
            if (!job.source_path.empty() && core::ExportPathsOverlap(job.source_path, job.target_path)) { bad.set_error("source and target overlap"); return bad; }
            Fd parent(Directory(Parent(job.target_path)));
            struct stat exists{};
            if (parent.value < 0 || fstat(parent.value, &job.target_parent) < 0) { bad.set_error("target parent is unavailable"); return bad; }
            if (fstatat(parent.value, Name(job.target_path).c_str(), &exists, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT) { bad.set_error("target already exists or cannot be inspected"); return bad; }
        }
        const auto token = Token();
        if (token.empty()) { bad.set_error("cannot create preview token"); return bad; }
        job.result.set_ok(true); job.result.set_preview_token(token);
        job.result.set_source_path(job.source_path); job.result.set_target_path(job.target_path);
        job.result.set_file_count(job.source.files); job.result.set_directory_count(job.source.directories);
        job.result.set_bytes(job.source.bytes);
        auto result = job.result;
        jobs_[token] = std::move(job);
        return result;
    }
    pkg::ManagerFilePlan Commit(const pkg::ManagerFileMutation& request) {
        if (worker_.joinable() && !running_) worker_.join();
        std::lock_guard<std::mutex> lock(mutex_);
        if (running_) { pkg::ManagerFilePlan result; result.set_error("another file operation is running"); return result; }
        const auto it = jobs_.find(request.preview_token());
        if (it == jobs_.end()) { pkg::ManagerFilePlan result; result.set_error("preview expired; create a new preview"); return result; }
        auto stripped = request; stripped.clear_preview_token();
        auto& job = it->second;
        if (job.request.SerializeAsString() != stripped.SerializeAsString() || job.result.committed() ||
            std::chrono::steady_clock::now() - job.created > std::chrono::minutes(2)) { auto result = job.result; result.set_ok(false); result.set_error("preview changed or expired"); return result; }
        std::string base, relative, error;
        if ((!job.source_path.empty() && (!ResolveManagerFile(root_, request.source(), request.action() != pkg::MANAGER_FILE_ACTION_COPY,
                base, relative, error) || base + "/" + relative != job.source_path)) ||
            (!job.target_path.empty() && (!ResolveManagerFile(root_, request.target(), true, base, relative, error) || base + "/" + relative != job.target_path))) {
            auto result = job.result; result.set_ok(false); result.set_error(error.empty() ? "storage policy changed after preview" : error); return result;
        }
        job.result.set_ok(true); job.result.clear_error(); job.result.set_processed_bytes(0); job.result.set_processed_files(0);
        job.result.set_running(true); running_ = true; cancel_ = false;
        const auto token = request.preview_token();
        try { worker_ = std::thread([this, token] { Execute(token); }); }
        catch (const std::system_error& error) { running_ = false; job.result.set_running(false); job.result.set_ok(false); job.result.set_error(error.what()); }
        return job.result;
    }
    pkg::ManagerFileTasks Tasks() {
        std::lock_guard<std::mutex> lock(mutex_);
        pkg::ManagerFileTasks result;
        std::vector<const Job*> ordered;
        for (const auto& job : jobs_) if (job.second.result.running() || job.second.result.committed() || !job.second.result.error().empty()) ordered.push_back(&job.second);
        std::sort(ordered.begin(), ordered.end(), [](const Job* a, const Job* b) { return a->created < b->created; });
        for (const auto* job : ordered) *result.add_tasks() = job->result;
        for (const auto& message : recovery_) result.add_recovery_messages(message);
        return result;
    }
    pkg::ManagerFilePlan Cancel(const std::string& token) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto it = jobs_.find(token);
        if (it != jobs_.end() && it->second.result.running()) cancel_ = true;
        return Find(token);
    }
private:
    int JournalDirectory() {
        Fd root(Directory(root_));
        if (root.value < 0) return -1;
        if (mkdirat(root.value, "file-jobs", 0700) < 0 && errno != EEXIST) return -1;
        int fd = openat(root.value, "file-jobs", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        struct stat st{};
        if (fd >= 0 && (fstat(fd, &st) < 0 || st.st_uid != 0 || (st.st_mode & 0077))) { close(fd); return -1; }
        return fd;
    }
    bool Journal(const Job& job) {
        Fd dir(JournalDirectory());
        const auto token = job.result.preview_token();
        pkg::ManagerFileJournal journal;
        *journal.mutable_plan() = job.result;
        const auto it = job.source.entries.find("");
        if (it != job.source.entries.end()) { journal.set_source_device(it->second.st_dev); journal.set_source_inode(it->second.st_ino); }
        const auto bytes = journal.SerializeAsString();
        Fd file(dir.value < 0 ? -1 : openat(dir.value, token.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (file.value < 0) return false;
        size_t offset = 0;
        while (offset < bytes.size()) {
            ssize_t count = write(file.value, bytes.data() + offset, bytes.size() - offset);
            if (count < 0 && errno == EINTR) continue;
            if (count <= 0) { unlinkat(dir.value, token.c_str(), 0); return false; }
            offset += count;
        }
        return fsync(file.value) == 0 && fsync(dir.value) == 0;
    }
    void Forget(const std::string& token) {
        Fd dir(JournalDirectory());
        if (dir.value >= 0) { unlinkat(dir.value, token.c_str(), 0); fsync(dir.value); }
    }
    void Recover() {
        Fd dir(JournalDirectory());
        DIR* listing = dir.value < 0 ? nullptr : fdopendir(dup(dir.value));
        if (!listing) return;
        size_t count = 0;
        while (const auto* entry = readdir(listing)) {
            const std::string token = entry->d_name;
            if (token.size() != 32 || token.find_first_not_of("0123456789abcdef") != std::string::npos) continue;
            if (++count > 64) { recovery_.push_back("中断任务过多，请检查 " + root_ + "/file-jobs"); break; }
            Fd file(openat(dir.value, token.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
            struct stat st{};
            char bytes[32768];
            pkg::ManagerFileJournal journal;
            if (file.value < 0 || fstat(file.value, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 0022) ||
                st.st_size <= 0 || st.st_size > static_cast<off_t>(sizeof(bytes)) || read(file.value, bytes, st.st_size) != st.st_size ||
                !journal.ParseFromArray(bytes, st.st_size) || journal.plan().preview_token() != token) continue;
            const auto& source = journal.plan().source_path();
            const auto& target = journal.plan().target_path();
            if ((!source.empty() && !core::IsExportPath(source, true)) || (!target.empty() && !core::IsExportPath(target, true))) continue;
            bool remains = false;
            Fd parent(source.empty() ? -1 : Directory(Parent(source)));
            const auto quarantine = ".yg-trash-" + token;
            if (parent.value >= 0 && fstatat(parent.value, quarantine.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
                if (st.st_dev == journal.source_device() && st.st_ino == journal.source_inode() && RenameNew(parent.value, quarantine, parent.value, Name(source))) {
                    fsync(parent.value);
                    recovery_.push_back("中断的移动或删除已恢复尚存源文件：" + source + "；请检查目标后再重试。");
                } else { remains = true; recovery_.push_back("源文件保留在 " + Parent(source) + "/" + quarantine + "，未覆盖原位置。"); }
            }
            Fd destination(target.empty() ? -1 : Directory(Parent(target)));
            const auto staged = ".yg-copy-" + token;
            if (destination.value >= 0 && fstatat(destination.value, staged.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
                remains = true; recovery_.push_back("中断的临时副本保留在 " + Parent(target) + "/" + staged + "；可在文件管理中检查或删除。");
            }
            if (!remains) Forget(token);
        }
        closedir(listing);
    }
    pkg::ManagerFilePlan Find(const std::string& token) {
        const auto it = jobs_.find(token);
        if (it != jobs_.end()) return it->second.result;
        pkg::ManagerFilePlan result; result.set_error("preview expired; create a new preview"); return result;
    }
    bool Copy(int source_parent, const std::string& source_name, int target_parent, const std::string& target_name,
              const std::string& relative, Job& job, bool private_target, uid_t owner, gid_t group, std::string& error) {
        if (cancel_) { error = "file operation cancelled by service shutdown"; return false; }
        const auto expected = job.source.entries.find(relative);
        struct stat before{};
        if (expected == job.source.entries.end() || fstatat(source_parent, source_name.c_str(), &before, AT_SYMLINK_NOFOLLOW) < 0 ||
            !Same(before, expected->second)) { error = "source changed after preview"; return false; }
        if (S_ISDIR(before.st_mode)) {
            if (mkdirat(target_parent, target_name.c_str(), 0700) < 0) { error = Error("cannot stage directory"); return false; }
            Fd source(openat(source_parent, source_name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            Fd target(openat(target_parent, target_name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            if (source.value < 0 || target.value < 0 || (private_target && fchown(target.value, owner, group) < 0)) { error = "cannot prepare copy directory"; return false; }
            DIR* dir = fdopendir(dup(source.value));
            if (!dir) { error = Error("cannot enumerate copy"); return false; }
            bool ok = true;
            while (const auto* entry = readdir(dir)) {
                if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
                const auto child = relative.empty() ? std::string(entry->d_name) : relative + "/" + entry->d_name;
                if (!Copy(source.value, entry->d_name, target.value, entry->d_name, child, job, private_target, owner, group, error)) { ok = false; break; }
            }
            closedir(dir);
            if (ok && fsync(target.value) < 0) { error = Error("cannot sync staged directory"); return false; }
            return ok;
        }
        Fd source(openat(source_parent, source_name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        Fd target(openat(target_parent, target_name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        struct stat pinned{};
        if (source.value < 0 || target.value < 0 || fstat(source.value, &pinned) < 0 || !Same(before, pinned) ||
            (private_target && fchown(target.value, owner, group) < 0)) { error = "cannot pin source or stage target"; return false; }
        char bytes[65536];
        while (!cancel_) {
            const ssize_t count = read(source.value, bytes, sizeof(bytes));
            if (count < 0 && errno == EINTR) continue;
            if (count < 0) { error = Error("cannot read source"); return false; }
            if (!count) break;
            ssize_t offset = 0;
            while (offset < count) {
                const ssize_t wrote = write(target.value, bytes + offset, count - offset);
                if (wrote < 0 && errno == EINTR) continue;
                if (wrote <= 0) { error = Error("cannot write staged copy"); return false; }
                offset += wrote;
            }
            std::lock_guard<std::mutex> lock(mutex_);
            jobs_[job.result.preview_token()].result.set_processed_bytes(jobs_[job.result.preview_token()].result.processed_bytes() + count);
        }
        struct stat after{};
        if (cancel_ || fstat(source.value, &after) < 0 || !Same(before, after) || fsync(target.value) < 0) { error = "source changed or copy did not sync"; return false; }
        { std::lock_guard<std::mutex> lock(mutex_); auto& result = jobs_[job.result.preview_token()].result; result.set_processed_files(result.processed_files() + 1); }
        return true;
    }
    void Execute(const std::string& token) {
        Job job;
        { std::lock_guard<std::mutex> lock(mutex_); job = jobs_.at(token); }
        std::string error;
        bool committed = false;
        Fd source_parent(job.source_path.empty() ? -1 : Directory(Parent(job.source_path)));
        Fd target_parent(job.target_path.empty() ? -1 : Directory(Parent(job.target_path)));
        const auto source_name = Name(job.source_path), target_name = Name(job.target_path);
        const auto staged = ".yg-copy-" + token, quarantine = ".yg-trash-" + token;
        struct stat parent{};
        if (!job.source_path.empty()) {
            Tree current;
            if (source_parent.value < 0 || fstat(source_parent.value, &parent) < 0 || parent.st_ino != job.source_parent.st_ino ||
                parent.st_dev != job.source_parent.st_dev || !Scan(source_parent.value, source_name, "", 0, current, error) || !Equal(current, job.source)) error = "source changed after preview";
        }
        if (!job.target_path.empty() && (target_parent.value < 0 || fstat(target_parent.value, &parent) < 0 ||
            parent.st_ino != job.target_parent.st_ino || parent.st_dev != job.target_parent.st_dev)) error = "target parent changed after preview";
        if (cancel_) error = "file operation cancelled";
        const bool journaled = error.empty() && job.request.action() != pkg::MANAGER_FILE_ACTION_MKDIR;
        if (journaled && !Journal(job)) error = "cannot sync file recovery journal";
        if (error.empty()) {
            const auto action = job.request.action();
            std::string public_user, public_suffix;
            const bool private_target = !SplitEmulatedPath(job.target_path, public_user, public_suffix);
            if (action == pkg::MANAGER_FILE_ACTION_MKDIR) {
                if (mkdirat(target_parent.value, target_name.c_str(), 0700) == 0) {
                    committed = true;
                    if (!job.request.target().shared_storage()) {
                        Fd target(openat(target_parent.value, target_name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
                        if (target.value < 0 || fchown(target.value, job.target_parent.st_uid, job.target_parent.st_gid) < 0) error = "directory created; ownership update failed";
                    }
                    fsync(target_parent.value);
                } else error = Error("cannot create directory");
            } else if (action == pkg::MANAGER_FILE_ACTION_DELETE) {
                if (RenameNew(source_parent.value, source_name, source_parent.value, quarantine)) {
                    fsync(source_parent.value);
                    committed = true;
                    if (!RemoveTree(source_parent.value, quarantine)) error = "deletion staged; remaining files are in " + Parent(job.source_path) + "/" + quarantine;
                    fsync(source_parent.value);
                } else error = Error("cannot stage deletion");
            } else if (action == pkg::MANAGER_FILE_ACTION_MOVE) {
                if (RenameNew(source_parent.value, source_name, target_parent.value, target_name)) {
                    committed = true;
                    if (fsync(target_parent.value) < 0 || fsync(source_parent.value) < 0)
                        error = "move completed; directory sync failed, durability is uncertain";
                } else error = "此位置无法安全移动，请使用复制；源文件已保留：" + std::string(strerror(errno));
            } else if (Copy(source_parent.value, source_name, target_parent.value, staged, "", job,
                            private_target, job.target_parent.st_uid, job.target_parent.st_gid, error)) {
                Tree current;
                if (!Scan(source_parent.value, source_name, "", 0, current, error) || !Equal(current, job.source)) error = "source changed while copying";
                if (error.empty() && RenameNew(target_parent.value, staged, target_parent.value, target_name)) {
                    committed = true;
                    if (fsync(target_parent.value) < 0) error = "copy completed; directory sync failed, source retained";
                } else if (error.empty()) error = Error("cannot publish target without overwriting");
            }
        }
        if (target_parent.value >= 0) RemoveTree(target_parent.value, staged);
        struct stat remaining{};
        const bool pending_source = source_parent.value >= 0 && fstatat(source_parent.value, quarantine.c_str(), &remaining, AT_SYMLINK_NOFOLLOW) == 0;
        const bool pending_target = target_parent.value >= 0 && fstatat(target_parent.value, staged.c_str(), &remaining, AT_SYMLINK_NOFOLLOW) == 0;
        if (journaled && !pending_source && !pending_target) Forget(token);
        { std::lock_guard<std::mutex> lock(mutex_); auto& result = jobs_[token].result;
          result.set_ok(committed); result.set_committed(committed); result.set_running(false); result.set_error(error); }
        running_ = false;
    }
    std::string root_;
    std::mutex mutex_;
    std::map<std::string, Job> jobs_;
    std::vector<std::string> recovery_;
    std::thread worker_;
    std::atomic<bool> running_{false}, cancel_{false};
};
} // namespace

bool ResolveManagerFile(const std::string& data_root, const pkg::ManagerFileRequest& request, bool writing,
                        std::string& root, std::string& relative, std::string& error) {
    if (request.user_id() < 0 || request.user_id() > 21474 ||
        (!request.relative_path().empty() && !core::IsExportPath(request.relative_path(), false))) { error = "invalid file scope"; return false; }
    relative = request.relative_path();
    if (request.shared_storage()) { root = PublicRoot(request.user_id()); return true; }
    if (!core::ValidatePackageName(request.package_name()).empty() ||
        (request.has_storage_location() && !pkg::StorageLocation_IsValid(request.storage_location()))) { error = "invalid app storage scope"; return false; }
    std::vector<pkg::ManagerRule> rules;
    if (!LoadStoredRules(data_root, rules, error)) return false;
    pkg::IsolationPolicy policy;
    policy.set_user_id(request.user_id()); policy.set_package_name(request.package_name());
    for (const auto& rule : rules) if (rule.policy().user_id() == request.user_id() && rule.policy().package_name() == request.package_name()) policy = rule.policy();
    if (request.has_storage_location()) policy.set_storage_location(request.storage_location());
    else {
        for (const auto& white : policy.whitelist_dirs()) if (core::MonitorContains(white, relative)) {
            root = PublicRoot(request.user_id()); return true;
        }
        for (const auto& share : policy.shared_folders()) if (core::MonitorContains(share.target_dir(), relative)) {
            if (writing && share.read_only()) { error = "shared folder is read-only"; return false; }
            auto owner = policy;
            owner.Clear(); owner.set_user_id(request.user_id()); owner.set_package_name(share.owner_package());
            for (const auto& rule : rules) if (rule.policy().user_id() == request.user_id() && rule.policy().package_name() == share.owner_package()) owner = rule.policy();
            root = core::IsolationDirFor(data_root, owner);
            relative = share.source_dir() + relative.substr(share.target_dir().size());
            return true;
        }
    }
    root = core::IsolationDirFor(data_root, policy);
    return true;
}

void RegisterFileHandlers(core::Dispatcher& dispatcher, const std::string& data_root) {
    auto service = std::make_shared<FileService>(data_root);
    dispatcher.Register(pkg::MSG_MANAGER_FILE_TASKS, [service](const pkg::Envelope& request, pkg::Envelope& out) {
        out = core::MakeResponse(request, request.type(), pkg::STATUS_OK, service->Tasks()); return true;
    });
    dispatcher.Register(pkg::MSG_MANAGER_FILE_CANCEL, [service](const pkg::Envelope& request, pkg::Envelope& out) {
        pkg::ManagerFileMutation mutation;
        if (!mutation.ParseFromString(request.payload())) out = core::MakeResponse(request, request.type(), pkg::STATUS_BAD_REQUEST, "malformed cancellation");
        else out = core::MakeResponse(request, request.type(), pkg::STATUS_OK, service->Cancel(mutation.preview_token()));
        return true;
    });
    for (auto type : {pkg::MSG_MANAGER_FILE_PLAN, pkg::MSG_MANAGER_FILE_COMMIT}) {
        dispatcher.Register(type, [service, type](const pkg::Envelope& request, pkg::Envelope& out) {
            pkg::ManagerFileMutation mutation;
            if (!mutation.ParseFromString(request.payload())) out = core::MakeResponse(request, type, pkg::STATUS_BAD_REQUEST, "malformed file operation");
            else out = core::MakeResponse(request, type, pkg::STATUS_OK, type == pkg::MSG_MANAGER_FILE_PLAN ? service->Preview(mutation) : service->Commit(mutation));
            return true;
        });
    }
    dispatcher.Register(pkg::MSG_MANAGER_SPACE, [data_root](const pkg::Envelope& request, pkg::Envelope& out) {
        pkg::ManagerFileRequest scope;
        std::string root, relative, error;
        if (!scope.ParseFromString(request.payload()) || !ResolveManagerFile(data_root, scope, false, root, relative, error)) {
            out = core::MakeResponse(request, request.type(), pkg::STATUS_BAD_REQUEST, error.empty() ? "invalid space request" : error); return true;
        }
        const auto path = root + (relative.empty() ? "" : "/" + relative);
        Fd parent(Directory(Parent(path)));
        Tree tree;
        if (parent.value < 0 || !Scan(parent.value, Name(path), "", 0, tree, error, true)) {
            out = core::MakeResponse(request, request.type(), pkg::STATUS_BAD_REQUEST, error.empty() ? "directory unavailable" : error); return true;
        }
        pkg::ManagerSpace result;
        result.set_bytes(tree.bytes); result.set_files(tree.files); result.set_directories(tree.directories); result.set_truncated(tree.truncated);
        struct statvfs disk{};
        if (fstatvfs(parent.value, &disk) == 0) result.set_available_bytes(disk.f_bavail * disk.f_frsize);
        std::map<std::string, pkg::ManagerSpaceEntry> children;
        for (const auto& entry : tree.entries) {
            if (entry.first.empty()) continue;
            const auto name = entry.first.substr(0, entry.first.find('/'));
            auto& child = children[name]; child.set_name(name);
            if (entry.first == name) child.set_directory(S_ISDIR(entry.second.st_mode));
            if (S_ISREG(entry.second.st_mode)) { child.set_bytes(child.bytes() + entry.second.st_size); child.set_files(child.files() + 1); }
        }
        std::vector<pkg::ManagerSpaceEntry> sorted;
        for (const auto& child : children) sorted.push_back(child.second);
        std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.bytes() > b.bytes(); });
        for (const auto& child : sorted) {
            if (result.children_size() == 128) { result.set_truncated(true); break; }
            *result.add_children() = child;
        }
        out = core::MakeResponse(request, request.type(), pkg::STATUS_OK, result);
        return true;
    });
}
} }
