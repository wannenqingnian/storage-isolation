// SPDX-License-Identifier: Apache-2.0
#include "posix/mount_service.h"
#include "posix/isolation_stats.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/xattr.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <thread>

#include "core/mount_planner.h"
#include "core/policy.h"
#include "posix/mount_ops.h"
#include "posix/policy_store.h"

namespace yg {
namespace posix {

namespace {

namespace pkg = yg::storage_isolation::v1;

std::string ErrnoMessage(const char* what) {
    return std::string(what) + ": " + strerror(errno);
}

bool PrepareMappedDirectory(const std::string& storage, const std::string& relative,
                            std::string& error) {
    int fd = OpenDirectorySafely(storage);
    size_t start = 0;
    while (fd >= 0 && start < relative.size()) {
        const size_t end = relative.find('/', start);
        const auto part = relative.substr(start, end - start);
        int next = openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0 && errno == ENOENT &&
            (mkdirat(fd, part.c_str(), 0777) == 0 || errno == EEXIST)) {
            next = openat(fd, part.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        }
        close(fd); fd = next;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (fd < 0) { error = "cannot safely prepare mapping directory: " + relative; return false; }
    close(fd);
    return true;
}

std::vector<std::string> SplitRelativePath(const std::string& path) {
    std::vector<std::string> parts;
    size_t start = 0;
    while (start <= path.size()) {
        const size_t slash = path.find('/', start);
        parts.push_back(path.substr(
            start, slash == std::string::npos ? std::string::npos : slash - start));
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return parts;
}

bool ExpandStorageRule(const std::string& storage, const std::string& rule,
                       std::vector<std::string>& out, std::string& error) {
    const std::string pattern = !rule.empty() && rule.front() == '!' ? rule.substr(1) : rule;
    const auto parts = SplitRelativePath(pattern);
    constexpr size_t kLimit = 512;
    std::function<bool(const std::string&, const std::string&, size_t)> walk =
        [&](const std::string& source, const std::string& relative, size_t index) {
            if (out.size() >= kLimit) return true;
            if (index == parts.size()) {
                out.push_back(relative);
                return true;
            }
            const std::string& part = parts[index];
            if (!core::HasPathWildcard(part)) {
                const std::string next_source = source + "/" + part;
                struct stat st{};
                if (lstat(next_source.c_str(), &st) != 0) return errno == ENOENT || errno == ENOTDIR;
                if (!S_ISDIR(st.st_mode)) return true;
                const std::string next_relative =
                    relative.empty() ? part : relative + "/" + part;
                return walk(next_source, next_relative, index + 1);
            }
            DIR* dir = opendir(source.c_str());
            if (!dir) {
                error = ErrnoMessage(("opendir " + source).c_str());
                return false;
            }
            bool ok = true;
            while (const dirent* entry = readdir(dir)) {
                if (out.size() >= kLimit) break;
                if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
                struct stat st{};
                if (fstatat(dirfd(dir), entry->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0 ||
                    !S_ISDIR(st.st_mode) || !core::PathPatternMatches(part, entry->d_name)) {
                    continue;
                }
                const std::string next_relative =
                    relative.empty() ? entry->d_name : relative + "/" + entry->d_name;
                if (!walk(source + "/" + entry->d_name, next_relative, index + 1)) {
                    ok = false;
                    break;
                }
            }
            closedir(dir);
            return ok;
        };
    return walk(storage, "", 0);
}

bool ExpandPolicyDirectories(const pkg::IsolationPolicy& policy,
                             const std::string& storage,
                             core::StorageLayout& layout,
                             std::vector<std::string>& expanded_dirs,
                             std::string& error) {
    const auto append = [](std::vector<std::string>& values, const std::string& value) {
        if (!value.empty() && std::find(values.begin(), values.end(), value) == values.end()) {
            values.push_back(value);
        }
    };
    for (const auto& rule : policy.whitelist_dirs()) {
        if (rule.empty() || rule.front() == '!') continue;
        std::vector<std::string> matches;
        if (!ExpandStorageRule(storage, rule, matches, error)) return false;
        for (const auto& match : matches) {
            append(layout.whitelisted_dirs, match);
            append(expanded_dirs, match);
        }
    }
    for (const auto& rule : policy.readonly_dirs()) {
        std::vector<std::string> matches;
        if (!ExpandStorageRule(storage, rule, matches, error)) return false;
        for (const auto& match : matches) {
            append(layout.readonly_dirs, match);
            append(expanded_dirs, match);
        }
    }
    for (const auto& rule : policy.whitelist_dirs()) {
        if (rule.size() < 2 || rule.front() != '!') continue;
        std::vector<std::string> matches;
        if (!ExpandStorageRule(storage, rule, matches, error)) return false;
        for (const auto& match : matches) append(layout.excluded_dirs, match);
    }
    std::stable_sort(layout.whitelisted_dirs.begin(), layout.whitelisted_dirs.end());
    std::stable_sort(layout.readonly_dirs.begin(), layout.readonly_dirs.end());
    std::stable_sort(layout.excluded_dirs.begin(), layout.excluded_dirs.end());
    return true;
}

bool PrepareEmptyDirectory(const std::string& path, std::string& error) {
    if (!Mkdirs(path, 0700, error)) return false;
    const int fd = OpenDirectorySafely(path);
    if (fd < 0) {
        error = "cannot open exclusion placeholder";
        return false;
    }
    struct stat st{};
    const bool ok = fstat(fd, &st) == 0 && st.st_uid == 0 && fchmod(fd, 0700) == 0;
    close(fd);
    if (!ok) error = "exclusion placeholder must be root-owned";
    return ok;
}

pkg::TransactionResult FailedResult(const core::Transaction& transaction,
                                     const std::string& error) {
    pkg::TransactionResult result;
    result.set_transaction_id(transaction.id());
    result.set_state(transaction.state());
    result.set_error(error);
    return result;
}

// Reads /proc/<pid>/mountinfo of another process.
bool ReadTargetMountInfo(int32_t pid, std::string& out_content, std::string& out_error) {
    return ReadSmallFile("/proc/" + std::to_string(pid) + "/mountinfo", out_content,
                         out_error);
}

bool LabelAppTree(int fd, const std::string& context, unsigned depth, size_t& remaining) {
    struct stat st{};
    if (depth > 128 || remaining == 0 || fstat(fd, &st) < 0 ||
        (!S_ISDIR(st.st_mode) && (!S_ISREG(st.st_mode) || st.st_nlink != 1))) return false;
    --remaining;
    if (fsetxattr(fd, "security.selinux", context.data(), context.size(), 0) < 0) return false;
    if (!S_ISDIR(st.st_mode)) return true;
    DIR* dir = fdopendir(fcntl(fd, F_DUPFD_CLOEXEC, 0));
    if (!dir) return false;
    bool ok = true;
    while (const dirent* entry = readdir(dir)) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        struct stat child{};
        if (fstatat(fd, entry->d_name, &child, AT_SYMLINK_NOFOLLOW) < 0) { ok = false; break; }
        if (S_ISLNK(child.st_mode)) continue;
        if (child.st_dev != st.st_dev) { ok = false; break; }
        const int next = openat(fd, entry->d_name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
        if (next < 0) { ok = false; break; }
        ok = LabelAppTree(next, context, depth + 1, remaining);
        close(next);
        if (!ok) break;
    }
    closedir(dir);
    return ok;
}

bool IsSupportedAppDataContext(const std::string& raw) {
    size_t len = raw.size();
    while (len > 0 && raw[len - 1] == '\0') --len;
    const std::string ctx = raw.substr(0, len);
    static constexpr const char kPrefix[] = "u:object_r:";
    static constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;
    if (ctx.rfind(kPrefix, 0) != 0) return false;
    const size_t colon = ctx.find(':', kPrefixLen);
    if (colon == std::string::npos || colon == kPrefixLen) return false;
    const std::string type = ctx.substr(kPrefixLen, colon - kPrefixLen);
    for (unsigned char ch : type) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
              (ch >= '0' && ch <= '9') || ch == '_')) {
            return false;
        }
    }
    static constexpr const char kAppSuffix[] = "_app_data_file";
    static constexpr size_t kAppSuffixLen = sizeof(kAppSuffix) - 1;
    const bool allowed_type =
        type == "app_data_file" ||
        type == "privapp_data_file" ||
        type == "system_app_data_file" ||
        (type.size() > kAppSuffixLen &&
         type.compare(type.size() - kAppSuffixLen, kAppSuffixLen, kAppSuffix) == 0);
    if (!allowed_type) return false;
    const std::string level = ctx.substr(colon + 1);
    if (level != "s0" && level.rfind("s0:", 0) != 0) return false;
    for (unsigned char ch : level) {
        if (ch <= 32 || ch >= 127) return false;
    }
    return true;
}

bool PrepareAppLabels(const pkg::IsolationPolicy& policy, const std::string& isolation_dir) {
    const std::string app_dir = "/data/user/" + std::to_string(policy.user_id()) + "/" + policy.package_name();
    char label[512];
    const ssize_t size = getxattr(app_dir.c_str(), "security.selinux", label, sizeof(label));
    if (size <= 0 || static_cast<size_t>(size) >= sizeof(label)) return false;
    const std::string context(label, static_cast<size_t>(size));
    if (!IsSupportedAppDataContext(context)) return false;
    int fd = OpenDirectorySafely(isolation_dir);
    if (fd < 0) return false;
    size_t remaining = 10000;
    const bool ok = LabelAppTree(fd, context, 0, remaining);
    close(fd);
    return ok;
}

bool LabelSharedTree(int fd, const std::string& context, unsigned depth, size_t& remaining) {
    struct stat st{};
    if (depth > 64 || !remaining || fstat(fd, &st) < 0 ||
        (!S_ISDIR(st.st_mode) && (!S_ISREG(st.st_mode) || st.st_nlink != 1))) return false;
    --remaining;
    if (fsetxattr(fd, "security.selinux", context.data(), context.size(), 0) < 0 ||
        fchmod(fd, S_ISDIR(st.st_mode) ? 0777 : (st.st_mode & 0111) | 0666) < 0) return false;
    if (!S_ISDIR(st.st_mode)) return true;
    DIR* dir = fdopendir(dup(fd));
    if (!dir) return false;
    bool ok = true;
    while (const auto* entry = readdir(dir)) {
        if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..")) continue;
        struct stat child{};
        if (fstatat(fd, entry->d_name, &child, AT_SYMLINK_NOFOLLOW) < 0) { ok = false; break; }
        if (S_ISLNK(child.st_mode)) continue;
        if (child.st_dev != st.st_dev) { ok = false; break; }
        const int next = openat(fd, entry->d_name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
        if (next < 0) { ok = false; break; }
        ok = LabelSharedTree(next, context, depth + 1, remaining); close(next);
        if (!ok) break;
    }
    closedir(dir); return ok;
}

bool PrepareSharedPath(const std::string& path, const std::string& storage, std::string& error) {
    char label[512];
    const ssize_t length = getxattr(storage.c_str(), "security.selinux", label, sizeof(label));
    if (length <= 0 || length >= static_cast<ssize_t>(sizeof(label))) { error = "cannot resolve shared storage security context"; return false; }
    const std::string context(label, length);
    if (context.rfind("u:object_r:fuse:", 0) != 0 && context.rfind("u:object_r:sdcardfs:", 0) != 0) { error = "unsupported shared storage security context"; return false; }
    const int fd = OpenDirectorySafely(path);
    size_t remaining = 10000;
    const bool ok = fd >= 0 && LabelSharedTree(fd, context, 0, remaining);
    if (fd >= 0) close(fd);
    if (!ok) error = "cannot prepare explicitly shared directory: " + path;
    return ok;
}

}  // namespace

MountService::MountService(MountServiceConfig config)
    : config_(std::move(config)),
      transactions_(TransactionsDir(config_.data_root)) {}

bool MountService::EnsureLayout(std::string& out_error) {
    for (const std::string& dir :
         {config_.data_root, TransactionsDir(config_.data_root), TmpDir(config_.data_root)}) {
        if (!Mkdirs(dir, 0700, out_error)) {
            return false;
        }
        const int fd = OpenDirectorySafely(dir);
        struct stat st{};
        const bool safe = fd >= 0 && fstat(fd, &st) == 0 && st.st_uid == 0 && fchmod(fd, 0700) == 0;
        if (fd >= 0) close(fd);
        if (!safe) { out_error = "daemon directories must be owned by root and cannot contain symlinks"; return false; }
    }
    return true;
}

bool MountService::PrepareIsolationDirectory(const pkg::IsolationPolicy& policy,
                                             const core::procfs::ProcessIdentity& identity,
                                             std::string& out_error,
                                             const std::vector<std::string>& expanded_dirs) {
    return MakeAppStorage(config_.data_root, policy, static_cast<uid_t>(identity.uid),
                          static_cast<gid_t>(identity.gid), out_error, expanded_dirs);
}

bool MountService::DetectLayout(int32_t user_id, int32_t target_pid, const std::string& mountinfo_content,
                                core::StorageLayout& out_layout, std::string& out_error) {
    std::vector<core::procfs::MountInfoEntry> entries;
    if (!core::procfs::ParseMountInfo(mountinfo_content, entries)) {
        out_error = "cannot parse target mountinfo";
        return false;
    }
    const core::PathExistsFn exists = [target_pid](const std::string& path) {
        struct stat st;
        const std::string target_path = "/proc/" + std::to_string(target_pid) + "/root" + path;
        return stat(target_path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    };
    if (!core::DetectSharedStorage(user_id, entries, exists,
                                   out_layout.shared_storage, out_error)) {
        return false;
    }
    out_layout.shared_storage_aliases =
        core::DetectSharedStorageAliases(user_id, entries, exists);
    return true;
}

MountService::WorkerRun MountService::RunWorker(const pkg::WorkerRequest& request,
                                                const core::Transaction& transaction) {
    WorkerRun run;

    // Write the request where the worker reads it.
    std::string serialized;
    if (!request.SerializeToString(&serialized)) {
        run.error = "cannot serialize worker request";
        return run;
    }
    const std::string request_path =
        TmpDir(config_.data_root) + "/" + transaction.id() + ".req";
    const std::string result_path =
        TmpDir(config_.data_root) + "/" + transaction.id() + ".res";

    std::string error;
    if (!transactions_.Save(transaction)) {
        run.error = "cannot persist mount transaction; worker not started";
        return run;
    }
    if (!WriteSmallFileAtomic(request_path, serialized, error)) {
        run.error = error;
        return run;
    }
    // A stale result from a previous run must not leak into this one.
    RemoveFile(result_path, error);

    // The worker is a single purpose process: no shell, no environment.
    const pid_t child = fork();
    if (child < 0) {
        run.error = ErrnoMessage("fork");
        return run;
    }
    if (child == 0) {
        // Child: exec the worker. Failure to exec is reported through the
        // exit code 127, the convention of the shell.
        const int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) {
                close(devnull);
            }
        }
        execl(config_.worker_path.c_str(), config_.worker_path.c_str(), "--request",
              request_path.c_str(), "--result", result_path.c_str(),
              static_cast<char*>(nullptr));
        _exit(127);
    }

    // Parent: wait with a timeout so a stuck worker cannot pin the daemon.
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(config_.worker_timeout_seconds);
    int status = 0;
    while (true) {
        const pid_t changed = waitpid(child, &status, WNOHANG);
        if (changed == child) {
            run.exited = true;
            run.exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            break;
        }
        if (changed < 0) {
            run.error = ErrnoMessage("waitpid");
            return run;
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            kill(child, SIGKILL);
            waitpid(child, &status, 0);
            run.error = "mount worker timed out after " +
                        std::to_string(config_.worker_timeout_seconds) + "s";
            return run;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    // Collect the result file, whatever the exit code was.
    std::string result_content;
    if (ReadSmallFile(result_path, result_content, error)) {
        run.result.ParseFromString(result_content);
    } else if (run.error.empty()) {
        run.error = "worker produced no result file (exit " +
                    std::to_string(run.exit_code) + ")";
    }

    RemoveFile(request_path, error);
    RemoveFile(result_path, error);
    return run;
}

pkg::TransactionResult MountService::Apply(const pkg::ApplyIsolationRequest& request,
                                          const core::procfs::ProcessIdentity* expected) {
    if (!request.has_policy() || request.target_pid() <= 0) {
        pkg::TransactionResult result;
        result.set_state(pkg::TRANSACTION_UNKNOWN);
        result.set_error("policy or target pid missing");
        return result;
    }

    const pkg::IsolationPolicy& policy = request.policy();

    // 1. The policy is validated before anything touches the filesystem.
    const std::string policy_error = core::ValidatePolicy(policy);
    if (!policy_error.empty()) {
        pkg::TransactionResult result;
        result.set_state(pkg::TRANSACTION_UNKNOWN);
        result.set_error(policy_error);
        return result;
    }

    core::Transaction transaction =
        transactions_.Begin(policy.package_name(), request.target_pid());

    // 2. Resolve the target identity. Reading it a second time inside the
    // worker guards against pid reuse in the gap between here and setns.
    core::procfs::ProcessIdentity identity;
    if (!ReadProcessIdentity(request.target_pid(), identity)) {
        transaction.SetState(pkg::TRANSACTION_UNKNOWN);
        return FailedResult(transaction, "cannot resolve target process identity");
    }
    if (expected && (!identity.Matches(*expected) || identity.uid != expected->uid)) {
        auto result = FailedResult(transaction, "zygisk target identity changed");
        result.set_state(pkg::TRANSACTION_UNKNOWN);
        return result;
    }

    std::string error;
    if (!EnsureLayout(error)) {
        return FailedResult(transaction, error);
    }
    // 3. Detect the storage layout from the target's own mountinfo.
    std::string mountinfo_content;
    if (!ReadTargetMountInfo(request.target_pid(), mountinfo_content, error)) {
        return FailedResult(transaction, error);
    }
    core::StorageLayout layout;
    if (!DetectLayout(policy.user_id(), request.target_pid(), mountinfo_content, layout, error)) {
        return FailedResult(transaction, error);
    }
    std::vector<std::string> expanded_dirs;
    if (!ExpandPolicyDirectories(policy, layout.shared_storage, layout, expanded_dirs, error)) {
        return FailedResult(transaction, error);
    }
    if (!PrepareIsolationDirectory(policy, identity, error, expanded_dirs)) {
        return FailedResult(transaction, error);
    }
    if (expected && !PrepareAppLabels(policy, core::IsolationDirFor(config_.data_root, policy))) {
        return FailedResult(transaction, "cannot prepare app SELinux labels");
    }
    if (!layout.excluded_dirs.empty()) {
        layout.exclusion_source = TmpDir(config_.data_root) + "/excluded-" +
            std::to_string(policy.user_id()) + "-" + policy.package_name();
        if (!PrepareEmptyDirectory(layout.exclusion_source, error)) {
            return FailedResult(transaction, error);
        }
    }
    // Directory preparation runs in the daemon's namespace; the worker's
    // sources and covering target must instead use the application's view.
    core::StorageLayout host_layout;
    if (!DetectLayout(policy.user_id(), getpid(), mountinfo_content, host_layout, error)) {
        return FailedResult(transaction, error);
    }
    std::vector<pkg::ManagerRule> stored;
    if (!LoadStoredRules(config_.data_root, stored, error)) return FailedResult(transaction, error);
    for (const auto& mapping : policy.path_mappings()) {
        if (!PrepareMappedDirectory(host_layout.shared_storage, mapping.final_path(), error)) return FailedResult(transaction, error);
        const pkg::PathMapping* parent = nullptr;
        for (const auto& candidate : policy.path_mappings()) {
            if (mapping.request_path().rfind(candidate.request_path() + "/", 0) == 0 &&
                (!parent || candidate.request_path().size() > parent->request_path().size())) parent = &candidate;
        }
        if (parent) {
            const auto target = parent->final_path() + mapping.request_path().substr(parent->request_path().size());
            if (!PrepareMappedDirectory(host_layout.shared_storage, target, error)) return FailedResult(transaction, error);
        } else for (const auto& dir : policy.whitelist_dirs()) {
            if (mapping.request_path().rfind(dir + "/", 0) == 0 &&
                !PrepareMappedDirectory(host_layout.shared_storage, mapping.request_path(), error)) return FailedResult(transaction, error);
        }
    }
    for (const auto& share : policy.shared_folders()) {
        pkg::IsolationPolicy owner;
        owner.set_package_name(share.owner_package()); owner.set_user_id(policy.user_id());
        for (const auto& rule : stored) if (rule.policy().package_name() == share.owner_package() && rule.policy().user_id() == policy.user_id()) owner = rule.policy();
        const auto source = core::IsolationDirFor(config_.data_root, owner) + "/" + share.source_dir();
        const int fd = OpenDirectorySafely(source);
        if (fd < 0) return FailedResult(transaction, "shared source directory is unavailable: " + source);
        close(fd);
        if (identity.uid % 100000 >= 10000 && identity.uid % 100000 < 20000 && !PrepareSharedPath(source, host_layout.shared_storage, error)) return FailedResult(transaction, error);
        layout.shared_sources.push_back(source);
    }
    // An owner's restart restores its private labels first; re-publish only explicitly shared subtrees.
    if (identity.uid % 100000 >= 10000 && identity.uid % 100000 < 20000) for (const auto& consumer : stored) {
        if (consumer.policy().user_id() != policy.user_id()) continue;
        for (const auto& share : consumer.policy().shared_folders()) if (share.owner_package() == policy.package_name()) {
            const auto source = core::IsolationDirFor(config_.data_root, policy) + "/" + share.source_dir();
            if (!PrepareSharedPath(source, host_layout.shared_storage, error)) return FailedResult(transaction, error);
        }
    }

    // 4. Build and journal the plan. BuildMountPlan resets the request, so
    //    the identity fields are filled in afterwards.
    const std::string isolation_dir = core::IsolationDirFor(config_.data_root, policy);
    pkg::WorkerRequest worker_request;
    if (!core::BuildMountPlan(policy, isolation_dir, layout, worker_request, error)) {
        return FailedResult(transaction, error);
    }
    worker_request.set_mode(pkg::WorkerRequest::MODE_APPLY);
    worker_request.set_target_pid(request.target_pid());
    worker_request.set_expected_starttime(identity.starttime);
    worker_request.set_expected_ns_inode(identity.ns_inode);
    worker_request.set_target_uid(identity.uid);
    worker_request.set_target_gid(identity.gid);

    for (const pkg::MountEntry& entry : worker_request.entries()) {
        core::JournalEntry journal_entry;
        journal_entry.op = entry.op();
        journal_entry.source = entry.source();
        journal_entry.target = entry.target();
        journal_entry.recursive = entry.recursive();
        transaction.AppendMount(journal_entry);
    }
    transaction.SetState(pkg::TRANSACTION_APPLYING);
    transactions_.Save(transaction);

    // 5. Run the worker.
    WorkerRun run = RunWorker(worker_request, transaction);
    if (!run.exited || run.exit_code != 0 || !run.result.ok() || run.result.state() != pkg::TRANSACTION_COMMITTED || run.result.applied_mounts_size() != worker_request.entries_size()) {
        transaction.SetState(pkg::TRANSACTION_ROLLBACK_REQUIRED);
        transaction.Fail(run.error.empty() ? run.result.error() : run.error);
        transactions_.Save(transaction);
        // The worker rolls its own mounts back; mark it done.
        const bool rolled_back = run.RolledBack();
        transaction.SetState(rolled_back ? pkg::TRANSACTION_ROLLED_BACK : pkg::TRANSACTION_ROLLBACK_REQUIRED);
        transactions_.Save(transaction);
        if (rolled_back) transactions_.Finish(transaction.id());
        pkg::TransactionResult result;
        result.set_transaction_id(transaction.id());
        result.set_state(rolled_back ? pkg::TRANSACTION_ROLLED_BACK : pkg::TRANSACTION_ROLLBACK_REQUIRED);
        result.set_error(run.error.empty() ? run.result.error() : run.error);
        for (const pkg::MountEntry& entry : run.result.applied_mounts()) {
            *result.add_applied_mounts() = entry;
        }
        return result;
    }

    // 6. The worker committed. Trust but verify from the daemon side too.
    transaction.SetState(pkg::TRANSACTION_VERIFYING);
    transactions_.Save(transaction);

    std::string after_content;
    if (!ReadTargetMountInfo(request.target_pid(), after_content, error)) {
        // The process may have exited right after the mount; the mounts die
        // with its namespace, so the transaction is still committed.
        transaction.SetState(pkg::TRANSACTION_COMMITTED);
        transactions_.Save(transaction);
        transactions_.Finish(transaction.id());
        if (!RecordSuccessfulIsolation(config_.data_root)) std::fprintf(stderr, "cannot persist successful isolation count\n");
        pkg::TransactionResult result;
        result.set_transaction_id(transaction.id());
        result.set_state(pkg::TRANSACTION_COMMITTED);
        return result;
    }

    std::vector<core::procfs::MountInfoEntry> after_entries;
    core::procfs::ParseMountInfo(after_content, after_entries);
    bool verified = true;
    std::string verify_error;
    for (const pkg::MountEntry& entry : run.result.applied_mounts()) {
        if (entry.op() != pkg::MOUNT_OP_BIND) {
            continue;
        }
        if (!core::procfs::HasMountAt(after_entries, entry.target())) {
            verified = false;
            verify_error = "mount vanished from target mountinfo: " + entry.target();
            break;
        }
    }

    if (!verified) {
        transaction.SetState(pkg::TRANSACTION_ROLLBACK_REQUIRED);
        transaction.Fail(verify_error);
        transactions_.Save(transaction);
        // Ask the worker to roll back what it did.
        pkg::WorkerRequest rollback;
        rollback.set_mode(pkg::WorkerRequest::MODE_REMOVE);
        rollback.set_target_pid(request.target_pid());
        rollback.set_expected_starttime(identity.starttime);
        rollback.set_expected_ns_inode(identity.ns_inode);
        for (const pkg::MountEntry& entry : run.result.applied_mounts()) {
            *rollback.add_entries() = entry;
        }
        const WorkerRun rollback_run = RunWorker(rollback, transaction);
        const bool rolled_back = rollback_run.RolledBack();
        if (rolled_back) transaction.SetState(pkg::TRANSACTION_ROLLED_BACK);
        const auto rollback_error = rollback_run.error.empty() ? rollback_run.result.error() : rollback_run.error;
        transaction.Fail(rolled_back ? verify_error : verify_error + "; rollback: " +
            (rollback_error.empty() ? "worker did not confirm rollback" : rollback_error));
        transactions_.Save(transaction);
        if (rolled_back) transactions_.Finish(transaction.id());
        pkg::TransactionResult result;
        result.set_transaction_id(transaction.id());
        result.set_state(transaction.state());
        result.set_error(transaction.error());
        return result;
    }

    transaction.SetState(pkg::TRANSACTION_COMMITTED);
    transactions_.Save(transaction);
    transactions_.Finish(transaction.id());
    if (!RecordSuccessfulIsolation(config_.data_root)) std::fprintf(stderr, "cannot persist successful isolation count\n");

    pkg::TransactionResult result;
    result.set_transaction_id(transaction.id());
    result.set_state(pkg::TRANSACTION_COMMITTED);
    result.set_worker_pid(0);
    for (const pkg::MountEntry& entry : run.result.applied_mounts()) {
        *result.add_applied_mounts() = entry;
    }
    return result;
}

pkg::TransactionResult MountService::RestoreStorageCovers(
    const pkg::IsolationPolicy& policy, int32_t target_pid,
    const std::vector<std::string>& targets,
    const core::procfs::ProcessIdentity* expected) {
    pkg::TransactionResult result;
    result.set_state(pkg::TRANSACTION_UNKNOWN);
    if (target_pid <= 0 || targets.empty()) {
        result.set_error("restore target or storage entry point missing");
        return result;
    }
    const std::string policy_error = core::ValidatePolicy(policy);
    if (!policy_error.empty()) {
        result.set_error(policy_error);
        return result;
    }

    core::Transaction transaction = transactions_.Begin(policy.package_name(), target_pid);
    core::procfs::ProcessIdentity identity;
    if (!ReadProcessIdentity(target_pid, identity)) {
        transaction.SetState(pkg::TRANSACTION_UNKNOWN);
        return FailedResult(transaction, "cannot resolve target process identity");
    }
    if (expected && (!identity.Matches(*expected) || identity.uid != expected->uid)) {
        transaction.SetState(pkg::TRANSACTION_UNKNOWN);
        return FailedResult(transaction, "target identity changed before mount restore");
    }

    std::string error;
    if (!EnsureLayout(error)) return FailedResult(transaction, error);
    const std::string isolation_dir = core::IsolationDirFor(config_.data_root, policy);
    const int source = OpenDirectorySafely(isolation_dir);
    if (source < 0) return FailedResult(transaction, "isolation directory is unavailable");
    close(source);

    pkg::WorkerRequest worker_request;
    worker_request.set_mode(pkg::WorkerRequest::MODE_APPLY);
    worker_request.set_target_pid(target_pid);
    worker_request.set_expected_starttime(identity.starttime);
    worker_request.set_expected_ns_inode(identity.ns_inode);
    worker_request.set_target_uid(identity.uid);
    worker_request.set_target_gid(identity.gid);
    for (const std::string& target : targets) {
        if (target.empty() || target[0] != '/') {
            return FailedResult(transaction, "invalid storage entry point");
        }
        auto* entry = worker_request.add_entries();
        entry->set_op(pkg::MOUNT_OP_BIND);
        entry->set_source(isolation_dir);
        entry->set_target(target);
        entry->set_recursive(true);
    }

    for (const pkg::MountEntry& entry : worker_request.entries()) {
        core::JournalEntry journal_entry;
        journal_entry.op = entry.op();
        journal_entry.source = entry.source();
        journal_entry.target = entry.target();
        journal_entry.recursive = entry.recursive();
        transaction.AppendMount(journal_entry);
    }
    transaction.SetState(pkg::TRANSACTION_APPLYING);
    transactions_.Save(transaction);

    const WorkerRun run = RunWorker(worker_request, transaction);
    if (!run.exited || run.exit_code != 0 || !run.result.ok() ||
        run.result.state() != pkg::TRANSACTION_COMMITTED ||
        run.result.applied_mounts_size() != worker_request.entries_size()) {
        transaction.SetState(pkg::TRANSACTION_ROLLBACK_REQUIRED);
        transaction.Fail(run.error.empty() ? run.result.error() : run.error);
        transactions_.Save(transaction);
        const bool rolled_back = run.RolledBack();
        transaction.SetState(rolled_back ? pkg::TRANSACTION_ROLLED_BACK
                                         : pkg::TRANSACTION_ROLLBACK_REQUIRED);
        transactions_.Save(transaction);
        if (rolled_back) transactions_.Finish(transaction.id());
        result.set_transaction_id(transaction.id());
        result.set_state(transaction.state());
        result.set_error(run.error.empty() ? run.result.error() : run.error);
        for (const pkg::MountEntry& entry : run.result.applied_mounts()) {
            *result.add_applied_mounts() = entry;
        }
        return result;
    }

    transaction.SetState(pkg::TRANSACTION_COMMITTED);
    transactions_.Save(transaction);
    transactions_.Finish(transaction.id());
    result.set_transaction_id(transaction.id());
    result.set_state(pkg::TRANSACTION_COMMITTED);
    for (const pkg::MountEntry& entry : run.result.applied_mounts()) {
        *result.add_applied_mounts() = entry;
    }
    return result;
}

pkg::TransactionResult MountService::Remove(
    const pkg::RemoveIsolationRequest& request) {
    pkg::TransactionResult result;
    result.set_state(pkg::TRANSACTION_UNKNOWN);

    if (request.target_pid() <= 0) {
        result.set_error("target pid missing");
        return result;
    }

    core::procfs::ProcessIdentity identity;
    if (!ReadProcessIdentity(request.target_pid(), identity)) {
        result.set_error("cannot resolve target process identity");
        return result;
    }

    // Rebuild the reverse plan from the isolation directory: the covering
    // bind at the shared storage mount point plus the whitelist binds.
    std::string error;
    if (!EnsureLayout(error)) {
        result.set_error(error);
        return result;
    }

    std::string mountinfo_content;
    if (!ReadTargetMountInfo(request.target_pid(), mountinfo_content, error)) {
        result.set_error(error);
        return result;
    }
    core::StorageLayout layout;
    if (!DetectLayout(request.user_id(), request.target_pid(), mountinfo_content, layout, error)) {
        result.set_error(error);
        return result;
    }

    // The policy is rebuilt from the request so the isolation directory can
    // be located.
    pkg::IsolationPolicy policy = StoredPolicy(config_.data_root, request.user_id(), request.package_name());
    if (request.whitelist_dirs_size()) { policy.clear_whitelist_dirs(); for (const auto& dir : request.whitelist_dirs()) policy.add_whitelist_dirs(dir); }
    const std::string policy_error = core::ValidatePolicy(policy);
    if (!policy_error.empty()) {
        result.set_error(policy_error);
        return result;
    }
    std::vector<std::string> expanded_dirs;
    if (!ExpandPolicyDirectories(policy, layout.shared_storage, layout, expanded_dirs, error)) {
        result.set_error(error);
        return result;
    }

    pkg::WorkerRequest worker_request;
    worker_request.set_mode(pkg::WorkerRequest::MODE_REMOVE);
    worker_request.set_target_pid(request.target_pid());
    worker_request.set_expected_starttime(identity.starttime);
    worker_request.set_expected_ns_inode(identity.ns_inode);

    // Detach order, which the worker executes as listed:
    //   1. the recursive copies of the whitelist directories, which the
    //      recursive bind placed under the shared storage mount point,
    //   2. the covering bind at the shared storage mount point,
    //   3. the original whitelist binds inside the isolation directory.
    // Steps 1 and 2 must precede 3 because the copy shares its source mount
    // with the original bind.
    const std::string isolation_dir = core::IsolationDirFor(config_.data_root, policy);
    std::vector<std::string> visible = layout.whitelisted_dirs;
    visible.erase(std::remove_if(visible.begin(), visible.end(), [&](const auto& dir) {
        for (const auto& mapping : policy.path_mappings()) if (dir == mapping.request_path() || dir.rfind(mapping.request_path() + "/", 0) == 0) return true;
        return false;
    }), visible.end());
    for (const auto& share : policy.shared_folders()) visible.push_back(share.target_dir());
    for (const auto& mapping : policy.path_mappings()) visible.push_back(mapping.request_path());
    for (const auto& dir : layout.readonly_dirs) visible.push_back(dir);
    for (const auto& dir : layout.excluded_dirs) visible.push_back(dir);
    std::stable_sort(visible.begin(), visible.end(), [](const auto& a, const auto& b) { return a.size() > b.size(); });

    std::vector<std::string> storage_roots{layout.shared_storage};
    storage_roots.insert(storage_roots.end(), layout.shared_storage_aliases.begin(),
                         layout.shared_storage_aliases.end());
    for (const std::string& root : storage_roots) for (const std::string& dir : visible) {
        pkg::MountEntry* entry = worker_request.add_entries();
        entry->set_op(pkg::MOUNT_OP_BIND);
        entry->set_target(root + "/" + dir);
    }

    for (const std::string& root : storage_roots) {
        pkg::MountEntry* cover = worker_request.add_entries();
        cover->set_op(pkg::MOUNT_OP_BIND);
        cover->set_target(root);
    }

    for (const std::string& dir : visible) {
        pkg::MountEntry* entry = worker_request.add_entries();
        entry->set_op(pkg::MOUNT_OP_BIND);
        entry->set_target(isolation_dir + "/" + dir);
    }

    core::Transaction transaction =
        transactions_.Begin(request.package_name(), request.target_pid());
    transaction.SetState(pkg::TRANSACTION_APPLYING);

    WorkerRun run = RunWorker(worker_request, transaction);
    result.set_transaction_id(transaction.id());
    if (!run.RolledBack()) {
        transaction.SetState(pkg::TRANSACTION_ROLLBACK_REQUIRED);
        result.set_state(pkg::TRANSACTION_ROLLBACK_REQUIRED);
        result.set_error(run.error.empty() ? run.result.error() : run.error);
        transactions_.Save(transaction);
        return result;
    }

    transaction.SetState(pkg::TRANSACTION_ROLLBACK_REQUIRED);
    transaction.SetState(pkg::TRANSACTION_ROLLED_BACK);
    result.set_state(pkg::TRANSACTION_ROLLED_BACK);
    transactions_.Save(transaction);
    transactions_.Finish(transaction.id());
    return result;
}

size_t MountService::pending_transaction_count() {
    std::vector<core::Transaction> pending;
    const bool ok = transactions_.PendingTransactions(pending);
    return pending.size() + (ok ? 0 : 1);
}

}  // namespace posix
}  // namespace yg
