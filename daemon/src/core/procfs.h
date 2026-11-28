// SPDX-License-Identifier: Apache-2.0
//
// Parsers for the /proc files the isolation engine depends on.
//
// Every function takes the file *content* as a string, so the parsing logic
// is unit testable with fixture data on any platform. Reading the files from
// the real filesystem is a one-line std::ifstream call done by the callers.
//
// Evidence: the formats follow proc(5) and the kernel's mountinfo source.
#ifndef YG_CORE_PROCFS_H
#define YG_CORE_PROCFS_H

#include <cstdint>
#include <string>
#include <vector>

namespace yg {
namespace core {
namespace procfs {

// ---------------------------------------------------------------------------
// Process identity
// ---------------------------------------------------------------------------

// Identity of one process, sufficient to survive pid reuse.
//
// starttime is field 22 of /proc/<pid>/stat in clock ticks; it is unique for
// the lifetime of the kernel, so (pid, starttime) identifies a process even
// after its pid was recycled. ns_inode is the inode of the mount namespace
// taken from /proc/<pid>/ns/mnt.
struct ProcessIdentity {
    int32_t pid = 0;
    int32_t uid = 0;
    int32_t gid = 0;
    uint64_t starttime = 0;
    uint64_t ns_inode = 0;
    std::string command;  // first cmdline entry, NUL separated

    bool Matches(const ProcessIdentity& other) const {
        return pid == other.pid && starttime == other.starttime &&
               ns_inode == other.ns_inode;
    }
};

// Parses /proc/<pid>/stat content and returns the starttime (field 22).
//
// The comm field may contain spaces and parentheses, so the parser splits
// after the last ')'.
bool ParseStatStartTime(const std::string& stat_content, uint64_t& out_starttime);

// Parses the first entry of /proc/<pid>/cmdline (NUL separated).
bool ParseCmdlineFirst(const std::string& cmdline_content, std::string& out_command);

// True for an app's main process or one of its private processes, whose
// cmdline is "<package>" or "<package>:<suffix>".
bool ProcessNameMatchesPackage(const std::string& command,
                               const std::string& package_name);

// Parses /proc/<pid>/status content and extracts the real uid/gid.
bool ParseStatusUidGid(const std::string& status_content, int32_t& out_uid,
                       int32_t& out_gid);

// Extracts the namespace inode from a readlink(2) result such as
// "mnt:[4026531840]".
bool ParseNsInode(const std::string& ns_link, uint64_t& out_inode);

// ---------------------------------------------------------------------------
// mountinfo
// ---------------------------------------------------------------------------

// One line of /proc/<pid>/mountinfo.
//
// Field layout per the kernel documentation:
//   id parent major:minor root mountpoint options [optional...] - fstype source superopts
struct MountInfoEntry {
    int32_t id = 0;
    int32_t parent = 0;
    std::string device;       // major:minor
    std::string root;         // root of the mount within the filesystem
    std::string mount_point;  // mount point, with \040 unescaped
    std::string options;      // per-mount options
    std::string fstype;
    std::string source;       // e.g. /dev/block/... or "mntfs" style names
    std::string super_options;

    // True when this entry has mount_point == `mount_point`.
    bool AtMountPoint(const std::string& mount_point) const {
        return this->mount_point == mount_point;
    }
};

// Parses one mountinfo line. Escaped spaces (\040) are unescaped in
// mount_point, root, source and super_options.
bool ParseMountInfoLine(const std::string& line, MountInfoEntry& out_entry);

// Parses a whole mountinfo file.
bool ParseMountInfo(const std::string& content, std::vector<MountInfoEntry>& out_entries);

// True when some entry has the given mount point. Optional `root_prefix`
// additionally requires the mount's root to start with it, which identifies
// a bind mount of a directory (bind mounts keep the source's device but show
// the bound subtree in root).
bool HasMountAt(const std::vector<MountInfoEntry>& entries,
                const std::string& mount_point,
                const std::string& root_prefix = std::string());

// Finds the mount that contains `path`, i.e. the longest mount point that is
// a path prefix of `path`. Returns false when nothing covers the path.
//
// This matters because on FUSE devices the visible directory
// /storage/emulated/0 is *not* a mount point: /storage/emulated is. A bind
// mount can still target the subdirectory, so detection must look at the
// containing mount instead of requiring the path itself to be a mount point.
bool FindContainingMount(const std::vector<MountInfoEntry>& entries,
                          const std::string& path, std::string& out_mount_point);

// Unescapes \040, \011, \012, \134 to their characters.
std::string UnescapeMountField(const std::string& field);

}  // namespace procfs
}  // namespace core
}  // namespace yg

#endif  // YG_CORE_PROCFS_H
