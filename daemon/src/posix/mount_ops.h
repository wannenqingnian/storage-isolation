// SPDX-License-Identifier: Apache-2.0
//
// Thin wrappers around the mount(2) family of syscalls.
//
// Every wrapper reports failures with the errno-derived message, so callers
// never have to format strerror themselves. No wrapper retries: transient
// conditions are the caller's policy.
#ifndef YG_POSIX_MOUNT_OPS_H
#define YG_POSIX_MOUNT_OPS_H

#include <string>
#include <vector>

#include <sys/mount.h>
#include <sys/types.h>

#include "core/procfs.h"
#include "core/policy.h"

namespace yg {
namespace posix {
bool MakeAppStorage(const std::string& data_root, const storage_isolation::v1::IsolationPolicy& policy,
                    uid_t uid, gid_t gid, std::string& error,
                    const std::vector<std::string>& expanded_dirs = {});
int OpenDirectorySafely(const std::string& path);

// Bind mounts `source` onto `target`. With `recursive` the bind carries
// submounts (MS_REC).
bool BindMount(const std::string& source, const std::string& target, bool recursive,
               std::string& out_error);

// Marks `target` as a slave mount (MS_REC | MS_SLAVE): mounts below it stop
// propagating outward while events from the master keep flowing in. This is
// the propagation strategy of the isolation engine, see
// docs/architecture.md section 5.4.
bool MakeSlave(const std::string& target, std::string& out_error);

// Marks `target` as private (MS_REC | MS_PRIVATE): no propagation in either
// direction. Kept for tests and diagnostics; the engine prefers slave.
bool MakePrivate(const std::string& target, std::string& out_error);

// Detaches the mount at `target` (MNT_DETACH).
bool LazyUnmount(const std::string& target, std::string& out_error);

// Creates all missing directories of `path` with mode 0700. Existing
// directories are left untouched.
bool Mkdirs(const std::string& path, mode_t mode, std::string& out_error);

// Changes owner and group of `path` (not recursive). Failing to chown is
// reported but not fatal: the caller decides.
bool Chown(const std::string& path, uid_t uid, gid_t gid, std::string& out_error);

// Opens the mount namespace of `pid` and joins it (setns CLONE_NEWNS).
//
// The caller must be single threaded: setns changes the mount namespace of
// the calling *thread*, and a multithreaded caller would end up with threads
// in different namespaces. The mount worker is a dedicated single threaded
// process for exactly this reason.
bool JoinMountNamespace(int32_t pid, std::string& out_error);

// Reads a small file (<= 1 MiB) into a string.
bool ReadSmallFile(const std::string& path, std::string& out_content,
                   std::string& out_error);

// Writes a small file atomically: temp file + rename.
bool WriteSmallFileAtomic(const std::string& path, const std::string& content,
                          std::string& out_error);

// Removes a file, ignoring "does not exist".
bool RemoveFile(const std::string& path, std::string& out_error);

// Reads the full identity of a process: pid, uid, gid, start time, mount
// namespace inode and command name.
//
// Returns false when the process vanished while reading.
bool ReadProcessIdentity(int32_t pid, core::procfs::ProcessIdentity& out_identity);

}  // namespace posix
}  // namespace yg

#endif  // YG_POSIX_MOUNT_OPS_H
