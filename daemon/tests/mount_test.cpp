// SPDX-License-Identifier: Apache-2.0
//
// Unit tests for the /proc parsers, the policy validation, the transaction
// state machine and the mount planner.
//
// The parsers are tested with fixture data taken from the kernel formats, so
// the tests do not depend on a running system.
#include "test_harness.h"

#include "core/mount_planner.h"
#include "core/policy.h"
#include "core/procfs.h"
#include "core/transaction.h"
#include "proto/isolation.pb.h"

namespace yg {
namespace tests {

namespace pkg = yg::storage_isolation::v1;

namespace {

// A /proc/<pid>/stat line in the kernel format.
//
// The comm field is "surfaceflinger". After the closing parenthesis the
// fields are state(1) ppid(2) pgrp(3) session(4) tty_nr(5) tpgid(6)
// flags(7) minflt(8) cminflt(9) majflt(10) cmajflt(11) utime(12) stime(13)
// cutime(14) cstime(15) priority(16) nice(17) num_threads(18)
// itrealvalue(19) starttime(20).
const char* kStatLine =
    "1234 (surfaceflinger) S 1 1234 1234 0 -1 4194560 1234 0 0 0 "
    "11 22 0 0 20 0 3 0 987654 12345678 900 18446744073709551615 "
    "1 2 3 4 5 6 7 8";

// A real mountinfo excerpt. Note the escaped space in "/mnt/root\040dir".
const char* kMountInfo =
    "22 28 0:21 / /storage rw,nosuid,nodev shared:12 - sdcardfs "
    "/mnt/user/0/emulated/0 rw,gid=1015\n"
    "23 28 0:21 / /storage/emulated/0 rw,nosuid,nodev shared:12 - sdcardfs "
    "/mnt/user/0/emulated/0 rw,gid=1015\n"
    "30 22 0:21 / /mnt/root\\040dir rw,relatime shared:12 - sdcardfs "
    "/mnt/user/0/emulated/0 rw\n";

}  // namespace

int RunProcfsTests() {
    // --- /proc/<pid>/stat -------------------------------------------------
    {
        uint64_t starttime = 0;
        EXPECT_TRUE(core::procfs::ParseStatStartTime(kStatLine, starttime));
        EXPECT_EQ(starttime, (static_cast<uint64_t>(987654)));
    }
    {
        // A comm field containing spaces and parentheses.
        //
        // After the closing parenthesis the fields are, in order:
        // state(1) ppid(2) pgrp(3) session(4) tty_nr(5) tpgid(6) flags(7)
        // minflt(8) cminflt(9) majflt(10) cmajflt(11) utime(12) stime(13)
        // cutime(14) cstime(15) priority(16) nice(17) num_threads(18)
        // itrealvalue(19) starttime(20)
        //
        // The field layout was verified against a real device:
        //   4398 (cat) R 2657 4398 4398 0 -1 4194560 847 0 0 0 0 0 0 0 20 0
        //   1 0 19856 ...
        // where 19856 is the starttime (field 20).
        const std::string tricky = "42 (my (weird) name) S 1 42 42 0 -1 0 0 0 "
                                  "0 0 0 0 0 0 20 0 1 0 555 0 0 0 0 0 0 0 0 0";
        uint64_t starttime = 0;
        EXPECT_TRUE(core::procfs::ParseStatStartTime(tricky, starttime));
        EXPECT_EQ(starttime, (static_cast<uint64_t>(555)));
    }
    {
        uint64_t starttime = 0;
        EXPECT_FALSE(core::procfs::ParseStatStartTime("garbage", starttime));
        EXPECT_FALSE(core::procfs::ParseStatStartTime("", starttime));
    }

    // --- /proc/<pid>/cmdline ----------------------------------------------
    {
        std::string command;
        const std::string cmdline = std::string("com.example.app\0--arg\0", 24);
        EXPECT_TRUE(core::procfs::ParseCmdlineFirst(cmdline, command));
        EXPECT_EQ_STR(command, "com.example.app");
        EXPECT_TRUE(core::procfs::ProcessNameMatchesPackage(command, "com.example.app"));
        EXPECT_TRUE(core::procfs::ProcessNameMatchesPackage("com.example.app:worker", "com.example.app"));
        EXPECT_FALSE(core::procfs::ProcessNameMatchesPackage("com.example.application", "com.example.app"));
        EXPECT_FALSE(core::procfs::ProcessNameMatchesPackage("com.example.app2", "com.example.app"));
    }
    {
        std::string command;
        EXPECT_FALSE(core::procfs::ParseCmdlineFirst(std::string("\0", 1), command));
    }

    // --- /proc/<pid>/status ------------------------------------------------
    {
        const std::string status =
            "Name:\tcom.example.app\nUmask:\t0077\nState:\tS (sleeping)\n"
            "Uid:\t10245\t10245\t10245\t10245\nGid:\t10245\t10245\t10245\t10245\n";
        int32_t uid = 0;
        int32_t gid = 0;
        EXPECT_TRUE(core::procfs::ParseStatusUidGid(status, uid, gid));
        EXPECT_EQ(uid, 10245);
        EXPECT_EQ(gid, 10245);
    }

    // --- namespace inode ---------------------------------------------------
    {
        uint64_t inode = 0;
        EXPECT_TRUE(core::procfs::ParseNsInode("mnt:[4026531840]", inode));
        EXPECT_EQ(inode, (static_cast<uint64_t>(4026531840)));
        EXPECT_FALSE(core::procfs::ParseNsInode("mnt:[abc]", inode));
        EXPECT_FALSE(core::procfs::ParseNsInode("not-a-link", inode));
    }

    // --- mountinfo ---------------------------------------------------------
    {
        std::vector<core::procfs::MountInfoEntry> entries;
        EXPECT_TRUE(core::procfs::ParseMountInfo(kMountInfo, entries));
        EXPECT_EQ(entries.size(), (static_cast<size_t>(3)));

        EXPECT_EQ(entries[0].id, 22);
        EXPECT_EQ(entries[0].parent, 28);
        EXPECT_EQ_STR(entries[0].device, "0:21");
        EXPECT_EQ_STR(entries[0].mount_point, "/storage");
        EXPECT_EQ_STR(entries[0].fstype, "sdcardfs");
        EXPECT_EQ_STR(entries[0].source, "/mnt/user/0/emulated/0");

        // The escaped space must be decoded.
        EXPECT_EQ_STR(entries[2].mount_point, "/mnt/root dir");
    }
    {
        std::vector<core::procfs::MountInfoEntry> entries;
        EXPECT_TRUE(core::procfs::ParseMountInfo(kMountInfo, entries));
        EXPECT_TRUE(core::procfs::HasMountAt(entries, "/storage/emulated/0"));
        EXPECT_FALSE(core::procfs::HasMountAt(entries, "/storage/emulated/1"));
        // The root prefix distinguishes a bind of a subtree.
        EXPECT_TRUE(core::procfs::HasMountAt(entries, "/storage", "/"));
        EXPECT_FALSE(core::procfs::HasMountAt(entries, "/storage", "/adb/"));
    }
    {
        std::vector<core::procfs::MountInfoEntry> entries;
        EXPECT_FALSE(core::procfs::ParseMountInfo("not a mountinfo line", entries));
    }

    return yg::tests::failure_count();
}

int RunPolicyTests() {
    {
        std::vector<pkg::ManagerRule> rules;
        std::string error;
        EXPECT_TRUE(core::ParseStoredRules("10192 com.example.app Pictures \"My Documents\"\n", rules, error));
        EXPECT_EQ(rules[0].policy().whitelist_dirs_size(), 2);
        EXPECT_EQ_STR(rules[0].policy().whitelist_dirs(1), "My Documents");
        EXPECT_FALSE(core::ParseStoredRules("10192 com.example.app \"unterminated\n", rules, error));
        EXPECT_FALSE(core::ParseStoredRules("10192 com.example.app \"Pictures\"junk\n", rules, error));
    }
    // --- whitelist directories --------------------------------------------
    EXPECT_TRUE(core::ValidateWhitelistDir("DCIM").empty());
    EXPECT_TRUE(core::ValidateWhitelistDir("Download").empty());
    EXPECT_TRUE(core::ValidateWhitelistDir("Android/data").empty());

    // Traversal must be rejected.
    EXPECT_FALSE(core::ValidateWhitelistDir("..").empty());
    EXPECT_FALSE(core::ValidateWhitelistDir("../etc").empty());
    EXPECT_FALSE(core::ValidateWhitelistDir("a/../../b").empty());
    EXPECT_FALSE(core::ValidateWhitelistDir("a/../b").empty());

    // Absolute paths must be rejected.
    EXPECT_FALSE(core::ValidateWhitelistDir("/DCIM").empty());
    EXPECT_FALSE(core::ValidateWhitelistDir("/").empty());

    // Empty components and empty names.
    EXPECT_FALSE(core::ValidateWhitelistDir("").empty());
    EXPECT_FALSE(core::ValidateWhitelistDir("a//b").empty());
    EXPECT_FALSE(core::ValidateWhitelistDir("a/").empty());

    // Reserved prefix.
    EXPECT_FALSE(core::ValidateWhitelistDir(".yg-internal").empty());

    // --- package names -----------------------------------------------------
    EXPECT_TRUE(core::ValidatePackageName("com.example.app").empty());
    EXPECT_TRUE(core::ValidatePackageName("com.example.app.pro").empty());
    EXPECT_TRUE(core::ValidatePackageName("a").empty());
    EXPECT_FALSE(core::ValidatePackageName("").empty());
    EXPECT_FALSE(core::ValidatePackageName("com..example").empty());
    EXPECT_FALSE(core::ValidatePackageName("com.example-app").empty());
    EXPECT_FALSE(core::ValidatePackageName("1com.example").empty());
    EXPECT_FALSE(core::ValidatePackageName("com.example.").empty());

    // --- provider targets --------------------------------------------------
    EXPECT_TRUE(core::IsSafeProviderTarget("Pictures/MyApp"));
    EXPECT_TRUE(core::IsSafeProviderTarget("Pictures/photo..jpg"));
    EXPECT_TRUE(core::IsSafeProviderTarget(
        "file:///storage/emulated/0/Download/archive..zip"));
    EXPECT_FALSE(core::IsSafeProviderTarget("../outside"));
    EXPECT_FALSE(core::IsSafeProviderTarget("Pictures/../outside"));
    EXPECT_FALSE(core::IsSafeProviderTarget(
        "file:///storage/emulated/0/Pictures/%2e%2e/outside"));
    EXPECT_FALSE(core::IsSafeProviderTarget(
        "file:///storage/emulated/0/Pictures%2Foutside"));
    EXPECT_FALSE(core::IsSafeProviderTarget(std::string("Pictures/\0x", 11)));

    // --- whole policy ------------------------------------------------------
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app");
        policy.set_user_id(0);
        policy.add_whitelist_dirs("DCIM");
        EXPECT_TRUE(core::ValidatePolicy(policy).empty());
    }
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app");
        policy.set_user_id(0);
        policy.add_whitelist_dirs("Pictures/*");
        policy.add_whitelist_dirs("!Pictures/Private");
        policy.add_readonly_dirs("Music/*");
        EXPECT_TRUE(core::ValidatePolicy(policy).empty());
        EXPECT_TRUE(core::PolicyAllowsRelativePath(policy, "Pictures/Public/photo.jpg"));
        EXPECT_FALSE(core::PolicyAllowsRelativePath(policy, "Pictures/Private/secret.jpg"));
        EXPECT_TRUE(core::PolicyAllowsRelativePath(policy, "Music/Album/song.flac"));
        EXPECT_FALSE(core::PolicyAllowsWritableRelativePath(policy, "Music/Album/song.flac"));
        EXPECT_TRUE(core::PolicyAllowsWritableRelativePath(policy, "Pictures/Public/photo.jpg"));
        EXPECT_FALSE(core::PolicyAllowsWritableRelativePath(policy, "Pictures/Private/secret.jpg"));
        EXPECT_TRUE(core::PolicyAllowsRelativePath(policy, "Pictures", true));
        EXPECT_FALSE(core::PolicyAllowsRelativePath(policy, "Pictures/Private", true));
        EXPECT_FALSE(core::PolicyAllowsRelativePath(policy, "Pictures/Private/Sub", true));
    }
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app");
        policy.set_user_id(0);
        policy.add_readonly_dirs("a");
        EXPECT_TRUE(core::ValidatePolicy(policy).empty());
    }
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app");
        policy.set_user_id(0);
        policy.add_readonly_dirs("!Pictures/Private");
        EXPECT_FALSE(core::ValidatePolicy(policy).empty());
    }
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app");
        policy.set_user_id(0);
        policy.add_whitelist_dirs("../escape");
        EXPECT_FALSE(core::ValidatePolicy(policy).empty());
    }
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app");
        policy.set_user_id(-1);
        EXPECT_FALSE(core::ValidatePolicy(policy).empty());
    }
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app"); policy.set_user_id(0);
        policy.add_whitelist_dirs("DCIM");
        auto* mapping = policy.add_path_mappings();
        mapping->set_request_path("Mapped"); mapping->set_final_path("DCIM");
        EXPECT_TRUE(core::ValidatePolicy(policy).empty());
    }
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app"); policy.set_user_id(0);
        policy.add_whitelist_dirs("DCIM");
        auto* mapping = policy.add_path_mappings();
        mapping->set_request_path("DCIM/inside"); mapping->set_final_path("Pictures");
        EXPECT_TRUE(core::ValidatePolicy(policy).empty());
    }
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app"); policy.set_user_id(0);
        auto* mapping = policy.add_path_mappings();
        mapping->set_request_path("Mapped"); mapping->set_final_path("Mapped");
        EXPECT_FALSE(core::ValidatePolicy(policy).empty());
    }

    // --- isolation directory layout ----------------------------------------
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app");
        policy.set_user_id(10);
        EXPECT_EQ_STR(core::IsolationDirFor("/data/adb/storage-isolation", policy),
                      "/data/adb/storage-isolation/isolated/10/com.example.app");
        EXPECT_EQ_STR(core::IsolationDirFor("/data/adb/storage-isolation/", policy),
                      "/data/adb/storage-isolation/isolated/10/com.example.app");
    }

    return yg::tests::failure_count();
}

int RunTransactionTests() {
    // --- allowed transitions ----------------------------------------------
    EXPECT_TRUE(core::TransactionTransitionAllowed(pkg::TRANSACTION_UNKNOWN,
                                                    pkg::TRANSACTION_PREPARED));
    EXPECT_TRUE(core::TransactionTransitionAllowed(pkg::TRANSACTION_PREPARED,
                                                    pkg::TRANSACTION_APPLYING));
    EXPECT_TRUE(core::TransactionTransitionAllowed(pkg::TRANSACTION_APPLYING,
                                                    pkg::TRANSACTION_VERIFYING));
    EXPECT_TRUE(core::TransactionTransitionAllowed(pkg::TRANSACTION_VERIFYING,
                                                    pkg::TRANSACTION_COMMITTED));
    EXPECT_TRUE(core::TransactionTransitionAllowed(pkg::TRANSACTION_APPLYING,
                                                    pkg::TRANSACTION_ROLLBACK_REQUIRED));
    EXPECT_TRUE(core::TransactionTransitionAllowed(pkg::TRANSACTION_ROLLBACK_REQUIRED,
                                                    pkg::TRANSACTION_ROLLED_BACK));

    // Forbidden transitions.
    EXPECT_FALSE(core::TransactionTransitionAllowed(pkg::TRANSACTION_COMMITTED,
                                                     pkg::TRANSACTION_ROLLED_BACK));
    EXPECT_FALSE(core::TransactionTransitionAllowed(pkg::TRANSACTION_ROLLED_BACK,
                                                     pkg::TRANSACTION_APPLYING));
    EXPECT_FALSE(core::TransactionTransitionAllowed(pkg::TRANSACTION_PREPARED,
                                                     pkg::TRANSACTION_COMMITTED));
    EXPECT_FALSE(core::TransactionTransitionAllowed(pkg::TRANSACTION_UNKNOWN,
                                                     pkg::TRANSACTION_UNKNOWN));

    // --- transaction object ------------------------------------------------
    {
        core::Transaction transaction("tx-1");
        EXPECT_TRUE(transaction.state() == pkg::TRANSACTION_UNKNOWN);
        transaction.Begin("com.example.app", 4242);
        EXPECT_TRUE(transaction.state() == pkg::TRANSACTION_PREPARED);
        EXPECT_TRUE(transaction.SetState(pkg::TRANSACTION_APPLYING));
        EXPECT_FALSE(transaction.SetState(pkg::TRANSACTION_COMMITTED));  // not allowed yet
        EXPECT_TRUE(transaction.SetState(pkg::TRANSACTION_VERIFYING));
        EXPECT_TRUE(transaction.SetState(pkg::TRANSACTION_COMMITTED));

        core::JournalEntry entry;
        entry.op = pkg::MOUNT_OP_BIND;
        entry.source = "/data/adb/storage-isolation/isolated/0/com.example.app";
        entry.target = "/storage/emulated/0";
        entry.recursive = true;
        transaction.AppendMount(entry);

        EXPECT_EQ(transaction.journal().size(), (static_cast<size_t>(1)));
    }

    // --- serialization round trip -----------------------------------------
    {
        core::Transaction transaction("tx-2");
        transaction.Begin("com.example.app", 99);
        transaction.SetState(pkg::TRANSACTION_APPLYING);
        core::JournalEntry entry;
        entry.op = pkg::MOUNT_OP_BIND;
        entry.source = "/data/src|/with|pipe and spaces";
        entry.target = "/storage/emulated/0";
        entry.recursive = true;
        transaction.AppendMount(entry);

        const std::string serialized = transaction.Serialize();
        core::Transaction parsed("");
        EXPECT_TRUE(core::Transaction::Deserialize(serialized, parsed));
        EXPECT_EQ_STR(parsed.id(), "tx-2");
        EXPECT_EQ_STR(parsed.package_name(), "com.example.app");
        EXPECT_EQ(parsed.target_pid(), 99);
        EXPECT_TRUE(parsed.state() == pkg::TRANSACTION_APPLYING);
        EXPECT_EQ(parsed.journal().size(), (static_cast<size_t>(1)));
        EXPECT_EQ_STR(parsed.journal()[0].source, "/data/src|/with|pipe and spaces");
        EXPECT_EQ_STR(parsed.journal()[0].target, "/storage/emulated/0");
        EXPECT_TRUE(parsed.journal()[0].recursive);
    }
    {
        core::Transaction parsed("");
        EXPECT_FALSE(core::Transaction::Deserialize("garbage", parsed));
        EXPECT_FALSE(core::Transaction::Deserialize("", parsed));
    }

    return yg::tests::failure_count();
}

int RunPlannerTests() {
    std::vector<core::procfs::MountInfoEntry> entries;
    EXPECT_TRUE(core::procfs::ParseMountInfo(kMountInfo, entries));

    // A simulated filesystem: only these paths exist as directories.
    // Detection needs it because /storage covers every user id.
    auto exists_only = [](std::initializer_list<const char*> paths) {
        std::vector<std::string> allowed;
        allowed.reserve(paths.size());
        for (const char* path : paths) {
            allowed.emplace_back(path);
        }
        return [allowed](const std::string& path) {
            for (const std::string& candidate : allowed) {
                if (candidate == path) {
                    return true;
                }
            }
            return false;
        };
    };

    // --- shared storage detection ----------------------------------------
    {
        std::string shared;
        std::string error;
        // /storage/emulated/0 exists and is covered by the /storage mount.
        EXPECT_TRUE(core::DetectSharedStorage(0, entries,
                                               exists_only({"/storage", "/storage/emulated/0"}),
                                               shared, error));
        EXPECT_EQ_STR(shared, "/storage/emulated/0");
    }
    {
        // The containing mount alone is not enough: /storage covers user 99
        // but that directory does not exist.
        std::string shared;
        std::string error;
        EXPECT_FALSE(core::DetectSharedStorage(
            99, entries, exists_only({"/storage", "/storage/emulated/0"}), shared, error));
        EXPECT_FALSE(error.empty());
    }
    {
        // A user without an /storage/emulated directory falls back to the
        // FUSE mount of the media provider.
        std::vector<core::procfs::MountInfoEntry> other;
        const std::string only_fuse =
            "30 22 0:21 / /mnt/user/7/emulated rw,relatime shared:12 - fuse /dev/fuse rw\n";
        EXPECT_TRUE(core::procfs::ParseMountInfo(only_fuse, other));
        std::string shared;
        std::string error;
        EXPECT_TRUE(core::DetectSharedStorage(
            7, other, exists_only({"/mnt/user/7/emulated/7"}), shared, error));
        EXPECT_EQ_STR(shared, "/mnt/user/7/emulated/7");
    }
    {
        // No candidate exists at all.
        std::string shared;
        std::string error;
        EXPECT_FALSE(core::DetectSharedStorage(0, entries, exists_only({}), shared, error));
        EXPECT_FALSE(error.empty());
    }
    {
        const std::string aliases =
            "40 28 0:83 / /mnt/user/7/emulated rw - fuse /dev/fuse rw\n"
            "41 28 254:40 /data /mnt/pass_through/7/emulated rw - ext4 /dev/block/dm-40 rw\n"
            "42 28 254:40 / /data rw - ext4 /dev/block/dm-40 rw\n";
        std::vector<core::procfs::MountInfoEntry> alias_entries;
        EXPECT_TRUE(core::procfs::ParseMountInfo(aliases, alias_entries));
        const auto detected = core::DetectSharedStorageAliases(
            7, alias_entries,
            exists_only({"/mnt/user/7/emulated/7", "/mnt/pass_through/7/emulated/7",
                         "/data/media/7"}));
        EXPECT_EQ(detected.size(), (static_cast<size_t>(3)));
        EXPECT_EQ_STR(detected[0], "/mnt/user/7/emulated/7");
        EXPECT_EQ_STR(detected[1], "/mnt/pass_through/7/emulated/7");
        EXPECT_EQ_STR(detected[2], "/data/media/7");
    }

    // --- isolation cover detection ---------------------------------------
    {
        // The real view is inside a mount, not itself a mount point. The
        // cover is visible as a mount rooted at the view path.
        EXPECT_TRUE(core::SharedStorageUnisolated(entries, "/storage/emulated/0", "/data/adb/storage-isolation/isolated/0/com.example.app"));
        const std::string cover = "31 23 0:22 / /storage/emulated/0 rw - fuse /dev/fuse rw\n";
        std::vector<core::procfs::MountInfoEntry> covered;
        EXPECT_TRUE(core::procfs::ParseMountInfo(kMountInfo + cover, covered));
        EXPECT_TRUE(core::SharedStorageUnisolated(covered, "/storage/emulated/0", "/data/adb/storage-isolation/isolated/0/com.example.app"));
        EXPECT_TRUE(core::SharedStorageUnisolated(covered, "/storage/emulated/99", "/data/adb/storage-isolation/isolated/99/com.example.app"));
        const std::vector<std::string> roots{"/storage/emulated/0", "/mnt/user/0/emulated/0"};
        EXPECT_TRUE(core::SharedStorageUnisolated(covered, roots, "/data/adb/storage-isolation/isolated/0/com.example.app"));
    }

    // --- plan construction -------------------------------------------------
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app");
        policy.set_user_id(0);
        policy.add_whitelist_dirs("DCIM");
        policy.add_whitelist_dirs("Download");

        core::StorageLayout layout;
        layout.shared_storage = "/storage/emulated/0";

        pkg::WorkerRequest request;
        std::string error;
        EXPECT_TRUE(core::BuildMountPlan(policy, "/data/isolated/com.example.app",
                                         layout, request, error));
        EXPECT_EQ(request.entries_size(), (6));

        // 1. slave on /storage
        EXPECT_TRUE(request.entries(0).op() == pkg::MOUNT_OP_SLAVE);
        EXPECT_EQ_STR(request.entries(0).target(), "/storage");

        // 2. whitelist binds, before the covering bind hides the sources
        EXPECT_TRUE(request.entries(1).op() == pkg::MOUNT_OP_SLAVE);
        EXPECT_EQ_STR(request.entries(1).target(), "/data");
        EXPECT_TRUE(request.entries(2).op() == pkg::MOUNT_OP_SLAVE);
        EXPECT_EQ_STR(request.entries(2).target(), "/mnt");
        EXPECT_TRUE(request.entries(3).op() == pkg::MOUNT_OP_BIND);
        EXPECT_EQ_STR(request.entries(3).source(), "/storage/emulated/0/DCIM");
        EXPECT_EQ_STR(request.entries(3).target(), "/data/isolated/com.example.app/DCIM");
        EXPECT_FALSE(request.entries(3).recursive());
        EXPECT_FALSE(request.entries(3).pin_source());

        EXPECT_TRUE(request.entries(4).op() == pkg::MOUNT_OP_BIND);
        EXPECT_EQ_STR(request.entries(4).source(), "/storage/emulated/0/Download");

        // 3. the covering recursive bind
        EXPECT_TRUE(request.entries(5).op() == pkg::MOUNT_OP_BIND);
        EXPECT_EQ_STR(request.entries(5).source(), "/data/isolated/com.example.app");
        EXPECT_EQ_STR(request.entries(5).target(), "/storage/emulated/0");
        EXPECT_TRUE(request.entries(5).recursive());
        EXPECT_FALSE(request.entries(5).pin_source());
        auto* share = policy.add_shared_folders();
        share->set_owner_package("com.owner.app"); share->set_source_dir("photos"); share->set_target_dir("Shared"); share->set_read_only(true);
        EXPECT_FALSE(core::BuildMountPlan(policy, "/data/isolated/com.example.app", layout, request, error));
        layout.shared_sources.push_back("/data/isolated/com.owner.app/photos");
        EXPECT_TRUE(core::BuildMountPlan(policy, "/data/isolated/com.example.app", layout, request, error));
        EXPECT_TRUE(request.entries(5).read_only());
        EXPECT_TRUE(request.entries(5).pin_source());
        EXPECT_EQ_STR(request.entries(5).target(), "/data/isolated/com.example.app/Shared");
    }

    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app"); policy.set_user_id(0);
        auto* mapping = policy.add_path_mappings();
        mapping->set_request_path("Mapped/Probe"); mapping->set_final_path("Pictures/YGProvider");
        core::StorageLayout layout; layout.shared_storage = "/storage/emulated/0";
        pkg::WorkerRequest request;
        std::string error;
        EXPECT_TRUE(core::BuildMountPlan(policy, "/data/isolated/com.example.app", layout,
                                         request, error));
        EXPECT_EQ(request.entries_size(), (5));
        EXPECT_TRUE(request.entries(3).op() == pkg::MOUNT_OP_BIND);
        EXPECT_EQ_STR(request.entries(3).source(), "/storage/emulated/0/Pictures/YGProvider");
        EXPECT_EQ_STR(request.entries(3).target(), "/data/isolated/com.example.app/Mapped/Probe");
        EXPECT_FALSE(request.entries(3).recursive());
        EXPECT_FALSE(request.entries(3).pin_source());
        EXPECT_TRUE(request.entries(4).op() == pkg::MOUNT_OP_BIND);
        EXPECT_EQ_STR(request.entries(4).target(), "/storage/emulated/0");
    }

    // A policy without whitelist produces only the slave and the cover.
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app");
        policy.set_user_id(0);
        core::StorageLayout layout;
        layout.shared_storage = "/storage/emulated/0";
        pkg::WorkerRequest request;
        std::string error;
        EXPECT_TRUE(core::BuildMountPlan(policy, "/data/isolated/x", layout, request,
                                         error));
        EXPECT_EQ(request.entries_size(), (4));
    }

    // Storage aliases receive the same recursive isolation cover.
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app");
        policy.set_user_id(0);
        core::StorageLayout layout;
        layout.shared_storage = "/storage/emulated/0";
        layout.shared_storage_aliases = {
            "/mnt/user/0/emulated/0", "/mnt/pass_through/0/emulated/0"};
        pkg::WorkerRequest request;
        std::string error;
        EXPECT_TRUE(core::BuildMountPlan(policy, "/data/isolated/x", layout, request,
                                         error));
        EXPECT_EQ(request.entries_size(), (6));
        EXPECT_EQ_STR(request.entries(3).target(), "/storage/emulated/0");
        EXPECT_EQ_STR(request.entries(4).target(), "/mnt/user/0/emulated/0");
        EXPECT_EQ_STR(request.entries(5).target(), "/mnt/pass_through/0/emulated/0");
        EXPECT_TRUE(request.entries(3).recursive());
        EXPECT_TRUE(request.entries(4).recursive());
        EXPECT_TRUE(request.entries(5).recursive());
    }

    return yg::tests::failure_count();
}

}  // namespace tests
}  // namespace yg
