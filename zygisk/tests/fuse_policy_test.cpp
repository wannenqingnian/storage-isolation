// SPDX-License-Identifier: Apache-2.0
#include "fuse_policy.h"
#include "test_harness.h"

namespace yg {
namespace tests {

int RunFusePolicyTests() {
    namespace pkg = storage_isolation::v1;
    EXPECT_TRUE(IsMediaProviderPackage("com.google.android.providers.media.module"));
    EXPECT_TRUE(IsMediaProviderPackage("com.android.providers.media.module"));
    EXPECT_FALSE(IsMediaProviderPackage("com.example.app"));

    EXPECT_TRUE(HasDefaultIgnorable("Pictures/\xE2\x80\x8BPrivate"));
    EXPECT_EQ_STR(RemoveDefaultIgnorable("Pictures/\xE2\x80\x8BPrivate"),
                  "Pictures/Private");
    EXPECT_FALSE(HasDefaultIgnorable("Pictures/Private"));
    EXPECT_EQ_STR(RemoveDefaultIgnorable("Pictures/\xC2\xADPrivate"),
                  "Pictures/Private");

    std::string relative;
    EXPECT_TRUE(NormalizeFuseStoragePath("/storage/emulated/0/Pictures/a.jpg", 0,
                                         &relative));
    EXPECT_EQ_STR(relative, "Pictures/a.jpg");
    EXPECT_TRUE(NormalizeFuseStoragePath("/data/media/0/Music/a.mp3", 0, &relative));
    EXPECT_EQ_STR(relative, "Music/a.mp3");
    EXPECT_TRUE(NormalizeFuseStoragePath("/mnt/user/0/emulated/0/Download/a", 0,
                                         &relative));
    EXPECT_EQ_STR(relative, "Download/a");
    EXPECT_TRUE(NormalizeFuseStoragePath("Pictures/a.jpg", 0, &relative));
    EXPECT_FALSE(NormalizeFuseStoragePath("../escape", 0, &relative));
    EXPECT_FALSE(NormalizeFuseStoragePath("/storage/emulated/10/Pictures/a", 0,
                                          &relative));
    EXPECT_FALSE(NormalizeFuseStoragePath("/storage/emulated/0/Pictures//a", 0,
                                          &relative));

    pkg::IsolationPolicy policy;
    policy.set_package_name("com.example.app");
    policy.set_user_id(0);
    policy.add_whitelist_dirs("Pictures/*");
    policy.add_whitelist_dirs("!Pictures/Private");
    policy.add_readonly_dirs("Music/*");
    FusePolicySet rules{{10123, policy}};
    std::string reason;
    EXPECT_TRUE(FuseStorageAccessAllowed(
        rules, 10123, "/storage/emulated/0/Pictures/Public/a.jpg", &reason));
    EXPECT_TRUE(reason.empty());
    EXPECT_FALSE(FuseStorageAccessAllowed(
        rules, 10123, "/storage/emulated/0/Pictures/Private/a.jpg", &reason));
    EXPECT_TRUE(FuseStorageAccessAllowed(
        rules, 10123, "/data/media/0/Music/Album/a.flac", &reason));
    EXPECT_FALSE(FuseStorageAccessAllowed(
        rules, 10123, "/storage/emulated/0/Download/a", &reason));
    EXPECT_FALSE(FuseStorageAccessAllowed(
        rules, 10124, "/storage/emulated/0/Pictures/Public/a.jpg", &reason));

    pkg::IsolationPolicy shared = policy;
    shared.set_package_name("com.example.shared");
    rules.push_back({10123, shared});
    EXPECT_TRUE(FuseStorageAccessAllowed(
        rules, 10123, "/storage/emulated/0/Music/Shared", &reason));

    pkg::IsolationPolicy shared_pictures;
    shared_pictures.set_package_name("com.example.shared.pictures");
    shared_pictures.set_user_id(0);
    shared_pictures.add_whitelist_dirs("Pictures");
    pkg::IsolationPolicy shared_music = shared_pictures;
    shared_music.set_package_name("com.example.shared.music");
    shared_music.clear_whitelist_dirs();
    shared_music.add_whitelist_dirs("Music");
    FusePolicySet shared_uid{
        {10127, shared_pictures}, {10127, shared_music}};
    EXPECT_TRUE(FuseStorageAccessAllowed(
        shared_uid, 10127, "/storage/emulated/0/Pictures/a.jpg", &reason,
        "com.example.shared.pictures"));
    EXPECT_FALSE(FuseStorageAccessAllowed(
        shared_uid, 10127, "/storage/emulated/0/Pictures/a.jpg", &reason,
        "com.example.shared.music"));

    pkg::IsolationPolicy mapped;
    mapped.set_package_name("com.example.mapped");
    mapped.set_user_id(0);
    auto* mapping = mapped.add_path_mappings();
    mapping->set_request_path("Download/Mapped");
    mapping->set_final_path("Pictures/Source");
    rules.push_back({10125, mapped});
    EXPECT_TRUE(FuseStorageAccessAllowed(
        rules, 10125, "/storage/emulated/0/Download/Mapped/a", &reason));

    pkg::IsolationPolicy owner;
    owner.set_package_name("com.example.owner");
    owner.set_user_id(0);
    owner.add_whitelist_dirs("Pictures");
    rules.push_back({10126, owner});
    const auto sqlite =
        "/storage/emulated/0/Android/media/com.example.owner/files/owner.db-shm";
    std::string owner_name;
    EXPECT_TRUE(IsPrivateOwnerSqlitePath(sqlite, 0, &owner_name, &relative));
    EXPECT_EQ_STR(owner_name, "com.example.owner");
    EXPECT_TRUE(PrivateOwnerSqliteAccessAllowed(rules, 10126, sqlite));
    EXPECT_TRUE(PrivateOwnerSqliteAccessAllowed(
        rules, 10126, sqlite, "com.example.owner"));
    pkg::IsolationPolicy owner_peer = owner;
    owner_peer.set_package_name("com.example.owner.peer");
    rules.push_back({10126, owner_peer});
    EXPECT_TRUE(PrivateOwnerSqliteAccessAllowed(
        rules, 10126, sqlite, "com.example.owner.peer"));
    EXPECT_FALSE(PrivateOwnerSqliteAccessAllowed(
        rules, 10124, "/storage/emulated/0/Android/media/com.example.owner/files/other.db"));
    EXPECT_TRUE(FuseNeedsUserspace(rules, 10126, sqlite));
    return 0;
}

}  // namespace tests
}  // namespace yg
