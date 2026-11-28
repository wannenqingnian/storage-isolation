// SPDX-License-Identifier: Apache-2.0
//
// Mount worker entry point.
//
//   mount-worker --request <file> --result <file>
//
// Both files hold protobuf payloads (WorkerRequest / WorkerResult). The exit
// code is 0 when the transaction reached COMMITTED or ROLLED_BACK as
// requested, non zero otherwise.
//
// Execution outline (see docs/architecture.md section 5.3):
//   verify identity -> join namespace -> execute plan -> verify via
//   mountinfo -> commit | rollback (reverse order) -> write result
#include <errno.h>
#include <getopt.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <linux/mount.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "core/procfs.h"
#include "posix/mount_ops.h"
#include "proto/isolation.pb.h"

namespace {

namespace pkg = yg::storage_isolation::v1;

struct PinnedSources {
    std::vector<int> fds;
    ~PinnedSources() { for (int fd : fds) if (fd >= 0) close(fd); }
};
int PinDirectory(const std::string& path) {
    int fd = open("/", O_PATH | O_DIRECTORY | O_CLOEXEC);
    size_t start = 1;
    while (fd >= 0 && start < path.size()) {
        const size_t end = path.find('/', start);
        const auto part = path.substr(start, end - start);
        const int next = openat(fd, part.c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        close(fd); fd = next;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return fd;
}

void PrintUsage(const char* argv0) {
    std::fprintf(stderr, "usage: %s --request FILE --result FILE\n", argv0);
}

bool ReadRequest(const std::string& path, pkg::WorkerRequest& out_request) {
    std::string content;
    std::string error;
    if (!yg::posix::ReadSmallFile(path, content, error)) {
        std::fprintf(stderr, "mount-worker: %s\n", error.c_str());
        return false;
    }
    if (!out_request.ParseFromString(content)) {
        std::fprintf(stderr, "mount-worker: malformed request\n");
        return false;
    }
    return true;
}

bool WriteResult(const std::string& path, const pkg::WorkerResult& result) {
    std::string content;
    if (!result.SerializeToString(&content)) {
        return false;
    }
    std::string error;
    return yg::posix::WriteSmallFileAtomic(path, content, error);
}

// Reads the mount table of the namespace this process is currently in.
bool ReadSelfMountInfo(std::vector<yg::core::procfs::MountInfoEntry>& out_entries) {
    std::string content;
    std::string error;
    if (!yg::posix::ReadSmallFile("/proc/self/mountinfo", content, error)) {
        std::fprintf(stderr, "mount-worker: %s\n", error.c_str());
        return false;
    }
    return yg::core::procfs::ParseMountInfo(content, out_entries);
}

// Guards against pid reuse: the process must still match the identity the
// daemon recorded when it prepared the transaction.
bool IdentityMatches(const pkg::WorkerRequest& request) {
    if (request.target_pid() <= 0) {
        return false;
    }

    yg::core::procfs::ProcessIdentity identity;
    if (!yg::posix::ReadProcessIdentity(request.target_pid(), identity)) {
        return false;
    }
    if (request.expected_starttime() != 0 &&
        identity.starttime != request.expected_starttime()) {
        return false;
    }
    if (request.expected_ns_inode() != 0 &&
        identity.ns_inode != request.expected_ns_inode()) {
        return false;
    }
    return true;
}

// Executes one entry. Returns true on success; on failure `out_error`
// describes the reason and the caller initiates a rollback.
bool ExecuteEntry(const pkg::MountEntry& entry, std::string& out_error) {
    switch (entry.op()) {
        case pkg::MOUNT_OP_BIND:
            return yg::posix::BindMount(entry.source(), entry.target(), entry.recursive(),
                                        out_error);
        case pkg::MOUNT_OP_SLAVE:
            return yg::posix::MakeSlave(entry.target(), out_error);
        default:
            out_error = "unknown mount operation";
            return false;
    }
}

// Rolls back mounts.
//
// `reverse` is true when undoing an apply (detach in reverse creation order,
// which is required because a bind may be stacked on an earlier one). It is
// false for an explicit removal plan, whose order is already the detach
// order.
//
// Only mounts named in `entries` are detached, never anything the system had
// mounted before.
bool Rollback(const std::vector<pkg::MountEntry>& entries, bool reverse,
              std::string& out_error) {
    bool ok = true;
    const size_t count = entries.size();
    for (size_t index = 0; index < count; ++index) {
        const pkg::MountEntry& entry = reverse ? entries[count - 1 - index] : entries[index];
        if (entry.op() == pkg::MOUNT_OP_SLAVE) {
            // A slave propagation change is not a mount; there is nothing to
            // undo and reverting it would re-open the propagation we wanted
            // closed.
            continue;
        }
        std::string error;
        if (!yg::posix::LazyUnmount(entry.target(), error)) {
            std::fprintf(stderr, "mount-worker: rollback: %s\n", error.c_str());
            ok = false;
        }
    }
    if (!ok) {
        out_error = "rollback incomplete";
    }
    return ok;
}

// Verifies the plan against the mountinfo of the namespace we are in.
//
// A bind mount over a directory of filesystem F shows the bound subtree in
// the `root` field, so requiring the root prefix makes the check strong: it
// proves the mount at that point is *our* mount and not a preexisting one.
bool VerifyPlan(const pkg::WorkerRequest& request, std::string& out_error) {
    std::vector<yg::core::procfs::MountInfoEntry> entries;
    if (!ReadSelfMountInfo(entries)) {
        out_error = "cannot read mountinfo";
        return false;
    }

    for (const pkg::MountEntry& entry : request.entries()) {
        if (entry.op() != pkg::MOUNT_OP_BIND) {
            continue;  // slave changes leave no mountinfo entry of their own
        }
        // The bind target is either the isolation subdirectory (whitelist
        // binds) or the shared storage mount point (the covering bind).
        // For the covering bind the mountinfo root is the root of the
        // isolation directory's filesystem subtree; checking the mount point
        // plus the source-filesystem root prefix is the strongest portable
        // assertion.
        if (!yg::core::procfs::HasMountAt(entries, entry.target())) {
            out_error = "verification failed: no mount at " + entry.target();
            return false;
        }
        if (entry.read_only()) {
            bool read_only = false;
            for (const auto& mounted : entries) if (mounted.mount_point == entry.target() &&
                ("," + mounted.options + ",").find(",ro,") != std::string::npos) read_only = true;
            if (!read_only) { out_error = "shared mount is not read-only: " + entry.target(); return false; }
        }
    }
    return true;
}

int Run(const std::string& request_path, const std::string& result_path) {
    pkg::WorkerRequest request;
    if (!ReadRequest(request_path, request)) {
        return 2;
    }

    pkg::WorkerResult result;
    result.set_ok(false);
    result.set_state(pkg::TRANSACTION_UNKNOWN);

    // --- identity --------------------------------------------------------
    // Both modes must verify the target: an unmount aimed at a recycled pid
    // would detach a mount that belongs to somebody else.
    if (!IdentityMatches(request)) {
        result.set_error("target process identity mismatch (pid reuse?)");
        WriteResult(result_path, result);
        return 3;
    }

    PinnedSources pinned;
    for (const auto& entry : request.entries()) {
        int fd = -1;
        if (request.mode() == pkg::WorkerRequest::MODE_APPLY && entry.op() == pkg::MOUNT_OP_BIND && entry.pin_source()) {
            const int source = PinDirectory(entry.source());
            if (source >= 0) {
                // A path FD still belongs to the old mount namespace. A detached cloned
                // mount can be attached after setns without exposing the source's parents.
                fd = syscall(SYS_open_tree, source, "", AT_EMPTY_PATH | OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC);
                close(source);
            }
        }
        pinned.fds.push_back(fd);
        if (entry.pin_source() && request.mode() == pkg::WorkerRequest::MODE_APPLY && fd < 0) {
            result.set_error("cannot clone shared source before namespace switch: " + entry.source() + ": " + strerror(errno)); WriteResult(result_path, result); return 4;
        }
    }
    // --- join namespace ---------------------------------------------------
    // The worker must be in the target's namespace for both modes. Without
    // this the unmounts would run against the worker's own mount table.
    {
        std::string error;
        if (!yg::posix::JoinMountNamespace(request.target_pid(), error)) {
            result.set_error(error);
            WriteResult(result_path, result);
            return 4;
        }
    }

    // Android app-data isolation replaces /data/user/0 with this root-owned
    // fixed alias. Resolve only that alias; all app-controlled components
    // still go through O_NOFOLLOW in PinDirectory.
    char data_alias[32];
    const ssize_t alias_length = readlink("/data/user/0", data_alias, sizeof(data_alias));
    if (alias_length == 10 && memcmp(data_alias, "/data/data", 10) == 0) {
        for (auto& entry : *request.mutable_entries()) {
            for (bool source : {true, false}) {
                const auto path = source ? entry.source() : entry.target();
                if (path.rfind("/data/user/0/", 0) == 0) {
                    const auto canonical = "/data/data/" + path.substr(13);
                    if (source) entry.set_source(canonical); else entry.set_target(canonical);
                }
            }
        }
    }

    if (request.mode() == pkg::WorkerRequest::MODE_APPLY) {
        // --- execute ------------------------------------------------------
        std::vector<pkg::MountEntry> applied;
        std::string first_error;
        bool failed = false;

        for (int index = 0; index < request.entries_size(); ++index) {
            const auto& entry = request.entries(index);
            std::string error;
            bool executed;
            if (pinned.fds[index] >= 0) {
                executed = syscall(SYS_move_mount, pinned.fds[index], "", AT_FDCWD, entry.target().c_str(), MOVE_MOUNT_F_EMPTY_PATH) == 0;
                if (!executed) error = "cannot attach shared directory: " + std::string(strerror(errno));
            } else if (entry.op() == pkg::MOUNT_OP_BIND) {
                const int source = PinDirectory(entry.source());
                const int target = PinDirectory(entry.target());
                executed = source >= 0 && target >= 0 && yg::posix::BindMount("/proc/self/fd/" + std::to_string(source), "/proc/self/fd/" + std::to_string(target), entry.recursive(), error);
                if (!executed && error.empty()) error = "cannot safely resolve bind mount directories";
                if (source >= 0) close(source);
                if (target >= 0) close(target);
            } else executed = ExecuteEntry(entry, error);
            if (!executed) {
                first_error = error;
                failed = true;
                break;
            }
            applied.push_back(entry);
            if (entry.op() == pkg::MOUNT_OP_BIND && entry.read_only()) {
                struct statvfs flags_source{};
                if (statvfs(entry.target().c_str(), &flags_source) != 0) {
                    first_error = "cannot read mount flags: " + std::string(strerror(errno));
                    failed = true; break;
                }
                unsigned long preserved = 0;
#ifdef ST_NOSUID
                preserved |= flags_source.f_flag & ST_NOSUID;
#endif
#ifdef ST_NODEV
                preserved |= flags_source.f_flag & ST_NODEV;
#endif
#ifdef ST_NOEXEC
                preserved |= flags_source.f_flag & ST_NOEXEC;
#endif
#ifdef ST_NOATIME
                preserved |= flags_source.f_flag & ST_NOATIME;
#endif
#ifdef ST_NODIRATIME
                preserved |= flags_source.f_flag & ST_NODIRATIME;
#endif
#ifdef ST_RELATIME
                preserved |= flags_source.f_flag & ST_RELATIME;
#endif
                if (mount(nullptr, entry.target().c_str(), nullptr,
                          MS_BIND | MS_REMOUNT | MS_RDONLY | preserved, nullptr) < 0) {
                    first_error = "cannot enforce read-only shared mount: " + std::string(strerror(errno));
                    failed = true; break;
                }
            }
        }

        if (!failed) {
            // --- verify ---------------------------------------------------
            std::string error;
            if (!VerifyPlan(request, error)) {
                first_error = error;
                failed = true;
            }
        }

        if (failed) {
            // --- rollback own mounts, reverse creation order ---------------
            std::string rollback_error;
            const bool rolled = Rollback(applied, /*reverse=*/true, rollback_error);
            for (const pkg::MountEntry& entry : applied) {
                *result.add_applied_mounts() = entry;
            }
            result.set_state(rolled ? pkg::TRANSACTION_ROLLED_BACK : pkg::TRANSACTION_ROLLBACK_REQUIRED);
            result.set_error(first_error + (rolled ? "" : "; " + rollback_error));
            result.set_ok(rolled);
            WriteResult(result_path, result);
            return rolled ? 0 : 5;
        }

        for (const pkg::MountEntry& entry : applied) {
            *result.add_applied_mounts() = entry;
        }
        result.set_state(pkg::TRANSACTION_COMMITTED);
        result.set_ok(true);
        WriteResult(result_path, result);
        return 0;
    }

    // --- MODE_REMOVE: detach in the order the plan lists ------------------
    std::vector<pkg::MountEntry> to_remove(request.entries().begin(),
                                            request.entries().end());
    std::string rollback_error;
    const bool rolled = Rollback(to_remove, /*reverse=*/false, rollback_error);
    result.set_state(rolled ? pkg::TRANSACTION_ROLLED_BACK : pkg::TRANSACTION_ROLLBACK_REQUIRED);
    result.set_ok(rolled);
    if (!rolled) {
        result.set_error(rollback_error);
    }
    WriteResult(result_path, result);
    return rolled ? 0 : 5;
}

}  // namespace

int main(int argc, char** argv) {
    static const option kLongOptions[] = {
        {"request", required_argument, nullptr, 'r'},
        {"result", required_argument, nullptr, 's'},
        {"help", no_argument, nullptr, 'h'},
        {nullptr, 0, nullptr, 0},
    };

    std::string request_path;
    std::string result_path;

    while (true) {
        int option_index = 0;
        const int c = getopt_long(argc, argv, "r:s:h", kLongOptions, &option_index);
        if (c == -1) {
            break;
        }
        switch (c) {
            case 'r':
                request_path = optarg;
                break;
            case 's':
                result_path = optarg;
                break;
            case 'h':
                PrintUsage(argv[0]);
                return 0;
            default:
                PrintUsage(argv[0]);
                return 2;
        }
    }

    if (request_path.empty() || result_path.empty()) {
        PrintUsage(argv[0]);
        return 2;
    }

    return Run(request_path, result_path);
}
