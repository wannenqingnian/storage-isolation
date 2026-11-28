// SPDX-License-Identifier: Apache-2.0
#include "core/mount_planner.h"

#include <algorithm>
#include <string>
#include <vector>

#include "core/policy.h"

namespace yg {
namespace core {

namespace pkg = yg::storage_isolation::v1;

namespace {

bool Within(const std::string& root, const std::string& path) {
    return !root.empty() && (path == root ||
        (path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
         path[root.size()] == '/'));
}

// Bind mounts rooted under /data show their root relative to the /data mount.
// /data/adb/... therefore appears as /adb/... in mountinfo.
bool IsIsolationRoot(const std::string& root, const std::string& isolation_dir) {
    if (root == isolation_dir) return true;
    return isolation_dir.rfind("/data/", 0) == 0 &&
           root == "/" + isolation_dir.substr(6);
}

// Ordered candidate paths of a user's shared storage.
//
// The order encodes the Android storage architecture:
//   1. /storage/emulated/<user>       the view apps are given
//   2. /mnt/user/<user>/emulated/<user>  the FUSE daemon's own mount
//   3. /mnt/runtime/default/emulated/<user>  the legacy runtime view
//   4. /mnt/pass_through/<user>/emulated/<user>  the raw view
//
// Note that on FUSE devices these are *directories inside* a mount, not
// mount points themselves: /storage/emulated is the mount and the user id is
// a subdirectory. Detection therefore checks the containing mount.
std::vector<std::string> SharedStorageCandidates(int32_t user_id) {
    const std::string user = std::to_string(user_id);
    return {
        "/storage/emulated/" + user,
        "/mnt/user/" + user + "/emulated/" + user,
        "/mnt/runtime/default/emulated/" + user,
        "/mnt/pass_through/" + user + "/emulated/" + user,
    };
}

std::vector<std::string> SharedStorageAliasCandidates(int32_t user_id) {
    const std::string user = std::to_string(user_id);
    return {
        "/mnt/user/" + user + "/emulated/" + user,
        "/mnt/runtime/default/emulated/" + user,
        "/mnt/runtime/read/emulated/" + user,
        "/mnt/runtime/write/emulated/" + user,
        "/mnt/runtime/full/emulated/" + user,
        "/mnt/installer/" + user + "/emulated/" + user,
        "/mnt/installer/emulated/" + user,
        "/mnt/androidwritable/" + user + "/emulated/" + user,
        "/mnt/androidwritable/emulated/" + user,
        "/mnt/pass_through/" + user + "/emulated/" + user,
        "/mnt/pass_through/emulated/" + user,
        "/data/media/" + user,
    };
}

}  // namespace

bool DetectSharedStorage(int32_t user_id,
                          const std::vector<procfs::MountInfoEntry>& mountinfo,
                          const PathExistsFn& path_exists,
                          std::string& out_shared_storage, std::string& out_error) {
    for (const std::string& candidate : SharedStorageCandidates(user_id)) {
        std::string containing;
        if (!procfs::FindContainingMount(mountinfo, candidate, containing)) {
            continue;
        }
        // A mount containing the path is not enough: /storage covers every
        // user id. The per user directory must exist.
        if (!path_exists(candidate)) {
            continue;
        }
        out_shared_storage = candidate;
        return true;
    }

    out_error = "no shared storage directory found for user " + std::to_string(user_id);
    return false;
}

std::vector<std::string> DetectSharedStorageAliases(
    int32_t user_id, const std::vector<procfs::MountInfoEntry>& mountinfo,
    const PathExistsFn& path_exists) {
    std::vector<std::string> aliases;
    for (const std::string& candidate : SharedStorageAliasCandidates(user_id)) {
        std::string containing;
        if (!procfs::FindContainingMount(mountinfo, candidate, containing)) continue;
        if (!path_exists(candidate)) continue;
        if (std::find(aliases.begin(), aliases.end(), candidate) == aliases.end()) {
            aliases.push_back(candidate);
        }
    }
    return aliases;
}

bool SharedStorageUnisolated(const std::vector<procfs::MountInfoEntry>& mountinfo,
                             const std::string& shared_storage,
                             const std::string& isolation_dir) {
    std::string containing;
    if (!procfs::FindContainingMount(mountinfo, shared_storage, containing)) return true;
    for (const auto& entry : mountinfo) {
        if (entry.mount_point != shared_storage) continue;
        if (!isolation_dir.empty() && IsIsolationRoot(entry.root, isolation_dir)) return false;
    }
    return !procfs::HasMountAt(mountinfo, containing, shared_storage);
}

bool SharedStorageUnisolated(const std::vector<procfs::MountInfoEntry>& mountinfo,
                             const std::vector<std::string>& shared_storage,
                             const std::string& isolation_dir) {
    return !MissingSharedStorageRoots(mountinfo, shared_storage, isolation_dir).empty();
}

std::vector<std::string> MissingSharedStorageRoots(
    const std::vector<procfs::MountInfoEntry>& mountinfo,
    const std::vector<std::string>& shared_storage,
    const std::string& isolation_dir) {
    std::vector<std::string> missing;
    for (const std::string& path : shared_storage) {
        if (SharedStorageUnisolated(mountinfo, path, isolation_dir)) {
            missing.push_back(path);
        }
    }
    return missing;
}

bool BuildMountPlan(const pkg::IsolationPolicy& policy, const std::string& isolation_dir,
                    const StorageLayout& layout, pkg::WorkerRequest& out_request,
                    std::string& out_error) {
    out_request = pkg::WorkerRequest{};

    if (isolation_dir.empty() || layout.shared_storage.empty()) {
        out_error = "isolation directory or shared storage missing";
        return false;
    }
    if (layout.shared_sources.size() != static_cast<size_t>(policy.shared_folders_size())) {
        out_error = "shared folder sources were not resolved"; return false;
    }

    out_request.set_mode(pkg::WorkerRequest::MODE_APPLY);
    out_request.mutable_entries()->Clear();

    // 1. Stop our mounts from propagating out of the target namespace.
    //    Slave (not private) keeps receiving the parent's dynamic mounts.
    {
        pkg::MountEntry* entry = out_request.mutable_entries()->Add();
        entry->set_op(pkg::MOUNT_OP_SLAVE);
        entry->set_target("/storage");
    }
    {
        pkg::MountEntry* entry = out_request.add_entries();
        entry->set_op(pkg::MOUNT_OP_SLAVE); entry->set_target("/data");
    }
    {
        pkg::MountEntry* entry = out_request.add_entries();
        entry->set_op(pkg::MOUNT_OP_SLAVE); entry->set_target("/mnt");
    }

    std::vector<std::string> whitelisted = layout.whitelisted_dirs;
    if (whitelisted.empty()) {
        for (const auto& rule : policy.whitelist_dirs()) {
            if (rule.empty() || rule.front() == '!' || !HasPathWildcard(rule)) {
                whitelisted.push_back(rule);
            }
        }
    }
    std::vector<std::string> readonly = layout.readonly_dirs;
    if (readonly.empty()) {
        for (const auto& rule : policy.readonly_dirs()) {
            if (!rule.empty() && !HasPathWildcard(rule)) readonly.push_back(rule);
        }
    }
    const auto append_unique = [](std::vector<std::string>& values, const std::string& value) {
        if (!value.empty() && std::find(values.begin(), values.end(), value) == values.end()) {
            values.push_back(value);
        }
    };
    std::vector<std::string> unique_whitelisted;
    for (const auto& dir : whitelisted) {
        if (PolicyAllowsRelativePath(policy, dir)) append_unique(unique_whitelisted, dir);
    }
    std::vector<std::string> unique_readonly;
    for (const auto& dir : readonly) {
        if (PolicyAllowsRelativePath(policy, dir)) {
            append_unique(unique_readonly, dir);
        }
    }

    // 2. Bind the whitelisted shared directories into the isolation
    //    directory. This must happen before the recursive bind covers
    //    /storage: afterwards the source paths would be hidden.
    for (const std::string& dir : unique_whitelisted) {
        bool mapped = false;
        for (const auto& mapping : policy.path_mappings()) if (dir == mapping.request_path() || dir.rfind(mapping.request_path() + "/", 0) == 0) mapped = true;
        if (mapped) continue;
        pkg::MountEntry* entry = out_request.mutable_entries()->Add();
        entry->set_op(pkg::MOUNT_OP_BIND);
        entry->set_source(layout.shared_storage + "/" + dir);
        entry->set_target(isolation_dir + "/" + dir);
        entry->set_recursive(false);
    }
    for (int i = 0; i < policy.shared_folders_size(); ++i) {
        auto* entry = out_request.add_entries();
        entry->set_op(pkg::MOUNT_OP_BIND); entry->set_source(layout.shared_sources[i]);
        entry->set_target(isolation_dir + "/" + policy.shared_folders(i).target_dir());
        entry->set_pin_source(true); entry->set_read_only(policy.shared_folders(i).read_only());
    }
    std::vector<pkg::PathMapping> mappings(policy.path_mappings().begin(), policy.path_mappings().end());
    std::stable_sort(mappings.begin(), mappings.end(), [](const auto& a, const auto& b) { return a.request_path().size() < b.request_path().size(); });
    for (const auto& mapping : mappings) {
        auto* entry = out_request.add_entries();
        entry->set_op(pkg::MOUNT_OP_BIND);
        entry->set_source(layout.shared_storage + "/" + mapping.final_path());
        entry->set_target(isolation_dir + "/" + mapping.request_path());
        entry->set_recursive(false);
    }
    std::vector<std::string> excluded = layout.excluded_dirs;
    if (!excluded.empty() && layout.exclusion_source.empty()) {
        out_error = "exclusion source was not prepared";
        return false;
    }
    std::stable_sort(excluded.begin(), excluded.end(),
                     [](const auto& a, const auto& b) { return a.size() < b.size(); });
    std::vector<std::string> unique_excluded;
    for (const auto& dir : excluded) {
        bool covered = false;
        for (const auto& parent : unique_excluded) if (Within(parent, dir)) covered = true;
        if (!covered) unique_excluded.push_back(dir);
    }
    for (const std::string& dir : unique_excluded) {
        auto* entry = out_request.add_entries();
        entry->set_op(pkg::MOUNT_OP_BIND);
        entry->set_source(layout.exclusion_source);
        entry->set_target(isolation_dir + "/" + dir);
        entry->set_pin_source(true);
    }
    for (const std::string& dir : unique_readonly) {
        auto* entry = out_request.add_entries();
        entry->set_op(pkg::MOUNT_OP_BIND);
        entry->set_source(layout.shared_storage + "/" + dir);
        entry->set_target(isolation_dir + "/" + dir);
        entry->set_recursive(true);
        entry->set_read_only(true);
    }

    // 3. Cover the shared storage view with the isolation directory. The
    //    recursive bind carries the whitelist mounts from step 2 along.
    {
        pkg::MountEntry* entry = out_request.mutable_entries()->Add();
        entry->set_op(pkg::MOUNT_OP_BIND);
        entry->set_source(isolation_dir);
        entry->set_target(layout.shared_storage);
        entry->set_recursive(true);
    }
    for (const std::string& alias : layout.shared_storage_aliases) {
        if (alias.empty() || alias == layout.shared_storage) continue;
        pkg::MountEntry* entry = out_request.add_entries();
        entry->set_op(pkg::MOUNT_OP_BIND);
        entry->set_source(isolation_dir);
        entry->set_target(alias);
        entry->set_recursive(true);
    }

    return true;
}

}  // namespace core
}  // namespace yg
