// SPDX-License-Identifier: Apache-2.0
//
// Tests for restoring isolation mounts without changing policy semantics.
#include "test_harness.h"

#include "core/procfs.h"
#include "core/mount_planner.h"
#include "core/policy.h"
#include "proto/isolation.pb.h"

namespace yg {
namespace tests {

int RunRestoreTests() {
    namespace pkg = yg::storage_isolation::v1;
    const std::string view = "/storage/emulated/0";
    const std::string cover =
        "31 23 0:22 / " + view + " rw - fuse /dev/fuse rw\n";
    const std::string isolated_cover =
        "31 23 254:40 /adb/storage-isolation/isolated/0/com.example.app " + view +
        " rw - ext4 /dev/block/dm-40 rw\n";
    const std::string other_cover =
        "31 23 254:40 /some/other/tree " + view + " rw - ext4 /dev/block/dm-40 rw\n";
    const std::string original =
        "22 28 0:21 / /storage rw,nosuid,nodev shared:12 - sdcardfs "
        "/mnt/user/0/emulated/0 rw,gid=1015\n";
    std::vector<core::procfs::MountInfoEntry> entries;
    EXPECT_TRUE(core::procfs::ParseMountInfo(original + cover, entries));
    EXPECT_TRUE(core::SharedStorageUnisolated(entries, view,
        "/data/adb/storage-isolation/isolated/0/com.example.app"));
    EXPECT_TRUE(core::procfs::ParseMountInfo(original + isolated_cover, entries));
    EXPECT_FALSE(core::SharedStorageUnisolated(entries, view,
        "/data/adb/storage-isolation/isolated/0/com.example.app"));
    EXPECT_TRUE(core::procfs::ParseMountInfo(original + other_cover, entries));
    EXPECT_TRUE(core::SharedStorageUnisolated(entries, view,
        "/data/user/0/com.example.app/files/yg-isolated"));

    {
        const std::string alias = "/mnt/user/0/emulated/0";
        const std::string alias_cover =
            "32 23 254:40 /adb/storage-isolation/isolated/0/com.example.app " +
            alias + " rw - ext4 /dev/block/dm-40 rw\n";
        std::vector<core::procfs::MountInfoEntry> covered;
        EXPECT_TRUE(core::procfs::ParseMountInfo(original + isolated_cover + alias_cover,
                                                 covered));
        const std::vector<std::string> roots{view, alias};
        EXPECT_TRUE(core::MissingSharedStorageRoots(
            covered, roots, "/data/adb/storage-isolation/isolated/0/com.example.app")
            .empty());
        EXPECT_TRUE(core::procfs::ParseMountInfo(original + isolated_cover, covered));
        const auto missing = core::MissingSharedStorageRoots(
            covered, roots, "/data/adb/storage-isolation/isolated/0/com.example.app");
        EXPECT_EQ(missing.size(), static_cast<size_t>(1));
        EXPECT_EQ_STR(missing[0], alias);
    }

    pkg::IsolationPolicy policy;
    policy.set_package_name("com.example.app");
    policy.set_user_id(0);
    policy.set_restore_mounts(false);
    policy.add_whitelist_dirs("DCIM");
    EXPECT_FALSE(policy.restore_mounts());
    policy.set_restore_mounts(true);
    EXPECT_TRUE(policy.restore_mounts());
    EXPECT_TRUE(core::ValidatePolicy(policy).empty());
    return yg::tests::failure_count();
}

}  // namespace tests
}  // namespace yg
