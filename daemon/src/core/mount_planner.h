// SPDX-License-Identifier: Apache-2.0
//
// Mount plan construction.
//
// A plan is the ordered list of mount operations that isolates one process.
// The planner is pure: it turns a validated policy plus the resolved
// filesystem layout into a list of operations, without touching the mount
// table. That keeps the planning logic unit testable and the execution
// confined to the mount worker.
//
// Plan order (see docs/architecture.md section 5):
//   1. MS_REC|MS_SLAVE on /storage: our mounts must not propagate out of
//      the target namespace, while dynamic mounts from the parent (OTG,
//      adoptable storage) still flow in.
//   2. Whitelist binds: real shared directories are bind mounted into the
//      isolation directory while all paths still resolve.
//   3. The recursive bind of the isolation directory over the shared storage
//      mount point, which carries the whitelist binds along.
//
// Rollback is the reverse order.
#ifndef YG_CORE_MOUNT_PLANNER_H
#define YG_CORE_MOUNT_PLANNER_H

#include <string>
#include <vector>

#include <functional>
#include <string>
#include <vector>

#include "core/procfs.h"
#include "proto/isolation.pb.h"

namespace yg {
namespace core {

namespace pkg = yg::storage_isolation::v1;

// Resolved filesystem layout of one device.
struct StorageLayout {
    // The shared storage mount point inside the target namespace, e.g.
    // /storage/emulated/0.
    std::string shared_storage;
    // Alternative paths to the same user storage inside the target namespace.
    std::vector<std::string> shared_storage_aliases;
    std::vector<std::string> shared_sources; // same order as policy.shared_folders
    // Relative directories expanded from wildcard rules for this mount.
    std::vector<std::string> whitelisted_dirs;
    std::vector<std::string> readonly_dirs;
    // Existing directories hidden by `!` rules from the real storage view.
    std::vector<std::string> excluded_dirs;
    // Root-owned empty directory used to hide excluded subtrees.
    std::string exclusion_source;
};

// Predicate deciding whether a path exists as a directory.
//
// Detection needs it: the containing mount of a candidate path is only
// meaningful when the per user directory itself was actually created. Without
// this check every user id would "match", because /storage covers them all.
using PathExistsFn = std::function<bool(const std::string&)>;

// Detects the shared storage directory for a user.
//
// Candidates in priority order, matching the Android storage architecture:
//   /storage/emulated/<user>                 the view apps are given
//   /mnt/user/<user>/emulated/<user>         the FUSE daemon's mount
//   /mnt/runtime/default/emulated/<user>     the legacy runtime view
//   /mnt/pass_through/<user>/emulated/<user> the raw view
//
// On FUSE devices these are directories *inside* a mount, not mount points:
// /storage/emulated is the mount and the user id is a subdirectory. A
// candidate is accepted when a mount contains it AND `path_exists` confirms it
// is a directory.
bool DetectSharedStorage(int32_t user_id,
                          const std::vector<procfs::MountInfoEntry>& mountinfo,
                          const PathExistsFn& path_exists,
                          std::string& out_shared_storage, std::string& out_error);

// Detects alternative paths that expose the same user storage. Each returned
// path must be covered too; otherwise root-capable processes can bypass the
// primary /storage view through an Android storage alias.
std::vector<std::string> DetectSharedStorageAliases(
    int32_t user_id, const std::vector<procfs::MountInfoEntry>& mountinfo,
    const PathExistsFn& path_exists);

// True when the target's mountinfo does not contain this policy's isolation
// cover. On FUSE devices the shared storage itself is a subdirectory, so the
// check must recognize the covering bind mounted at that subdirectory.
// Detection is mountinfo based, so a lost cover can be recognized without
// entering the target namespace and an existing cover is never reapplied.
bool SharedStorageUnisolated(const std::vector<procfs::MountInfoEntry>& mountinfo,
                             const std::string& shared_storage,
                             const std::string& isolation_dir);

bool SharedStorageUnisolated(const std::vector<procfs::MountInfoEntry>& mountinfo,
                             const std::vector<std::string>& shared_storage,
                             const std::string& isolation_dir);

// Returns only the storage entry points that do not currently carry this
// policy's isolation root. Restoration uses this to avoid stacking another
// cover over entry points that are already isolated.
std::vector<std::string> MissingSharedStorageRoots(
    const std::vector<procfs::MountInfoEntry>& mountinfo,
    const std::vector<std::string>& shared_storage,
    const std::string& isolation_dir);

// Builds the mount plan for one policy.
//
// Preconditions enforced by the caller:
//   * the policy passed ValidatePolicy
//   * the isolation directory exists on the host
bool BuildMountPlan(const pkg::IsolationPolicy& policy, const std::string& isolation_dir,
                    const StorageLayout& layout, pkg::WorkerRequest& out_request,
                    std::string& out_error);

}  // namespace core
}  // namespace yg

#endif  // YG_CORE_MOUNT_PLANNER_H
