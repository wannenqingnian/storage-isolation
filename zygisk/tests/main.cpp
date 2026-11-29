// SPDX-License-Identifier: Apache-2.0
#include "rules.h"
#include "fuse_policy.h"
#include "hidden_redirect.h"
#include "provider_policy.h"
#include "posix/mount_service.h"
#include "posix/mount_ops.h"
#include "test_harness.h"
#include <unistd.h>
#include <sys/stat.h>

namespace yg {
namespace tests {
int RunFusePolicyTests();
}  // namespace tests
}  // namespace yg

namespace yg {
std::string test_provider_path;
std::string ReadProviderColumn(JNIEnv*, const std::string&, const char*) { return test_provider_path; }
}

int main() {
    namespace pkg = yg::storage_isolation::v1;
    yg::tests::RunFusePolicyTests();
    {
        pkg::IsolationPolicy ro;
        ro.set_user_id(0); ro.add_readonly_dirs("Pictures/Readonly");
        ro.mutable_provider()->set_restrict_media(true);
        ro.mutable_provider()->set_restrict_downloads(true);
        yg::ProviderRequest request;
        request.kind = yg::ProviderKind::kMedia; request.action = yg::ProviderAction::kOpen;
        request.uri = "content://media/external/images/media/1";
        request.relative_path = "Pictures/Readonly";
        for (const auto& mode : {"w", "wt", "wa", "rw", "rwt"}) {
            request.mode = mode;
            EXPECT_FALSE(yg::EvaluateProviderRequest(ro, request).allowed);
        }
        request.mode = "r";
        EXPECT_TRUE(yg::EvaluateProviderRequest(ro, request).allowed);
        ro.mutable_provider()->set_restrict_media(false);
        ro.mutable_provider()->set_restrict_downloads(false);
        request.mode = "rw";
        EXPECT_FALSE(yg::EvaluateProviderRequest(ro, request).allowed);
        request.kind = yg::ProviderKind::kDownloads;
        request.mode = "rw";
        EXPECT_FALSE(yg::EvaluateProviderRequest(ro, request).allowed);
        request.kind = yg::ProviderKind::kExternalStorage;
        request.uri = "content://com.android.externalstorage.documents/document/primary%3APictures%2FReadonly%2Fphoto.png";
        request.data_path = "/storage/emulated/0/Pictures/Readonly/photo.png";
        EXPECT_FALSE(yg::EvaluateProviderRequest(ro, request).allowed);
        request.mode = "r";
        EXPECT_TRUE(yg::EvaluateProviderRequest(ro, request).allowed);
        EXPECT_EQ_STR(yg::ProviderDirectorySelection(ro, yg::ProviderKind::kMedia, true), "0");
        ro.add_whitelist_dirs("Pictures");
        EXPECT_FALSE(yg::core::PolicyAllowsWritableRelativePath(ro, "Pictures/Readonly/photo.png"));
        EXPECT_TRUE(yg::core::PolicyAllowsWritableRelativePath(ro, "Pictures/Other/photo.png"));
        EXPECT_TRUE(yg::ProviderDirectorySelection(ro, yg::ProviderKind::kMedia, true).find("AND NOT") != std::string::npos);
    }
    pkg::IsolationPolicy policy;
    const std::string rules = "# comment\n10192 com.example.app DCIM Download\n110192 com.example.app Pictures\n";
    EXPECT_TRUE(yg::SelectZygiskRule(rules, 10192, "com.example.app", policy));
    EXPECT_EQ(policy.user_id(), 0);
    EXPECT_EQ(policy.whitelist_dirs_size(), 2);
    EXPECT_TRUE(yg::SelectZygiskRule(rules, 110192, "com.example.app", policy));
    EXPECT_EQ(policy.user_id(), 1);
    EXPECT_EQ_STR(policy.whitelist_dirs(0), "Pictures");
    EXPECT_FALSE(yg::SelectZygiskRule(rules, 10193, "com.example.app", policy));
    EXPECT_FALSE(yg::SelectZygiskRule(rules, 10192, "com.example.other", policy));
    EXPECT_FALSE(yg::SelectZygiskRule("10192 com.example.app ../escape", 10192, "com.example.app", policy));
    EXPECT_FALSE(yg::SelectZygiskRule(rules, 99000, "com.example.app", policy));
    EXPECT_FALSE(yg::SelectZygiskRule(rules, -1, "com.example.app", policy));
    EXPECT_FALSE(yg::SelectZygiskRule(std::string(65537, 'x'), 10192, "com.example.app", policy));
    const std::string provider_rules =
        "10195 com.yg.storageisolation.peer DCIM Pictures Download\n"
        "#yg-policy 0a1c636f6d2e79672e73746f7261676569736f6c6174696f6e2e706565721a044443494d1a0850696374757265731a08446f776e6c6f6164322e080110011a1350696374757265732f594750726f76696465722213446f776e6c6f61642f594750726f7669646572";
    EXPECT_TRUE(yg::SelectZygiskRule(
        provider_rules, 10195, "com.yg.storageisolation.peer", policy));
    EXPECT_TRUE(policy.provider().restrict_media());
    EXPECT_TRUE(policy.provider().restrict_downloads());
    EXPECT_EQ_STR(policy.provider().media_target_dir(), "Pictures/YGProvider");
    std::string crlf_rules;
    for (char c : provider_rules) {
        if (c == '\n') crlf_rules += '\r';
        crlf_rules += c;
    }
    EXPECT_TRUE(yg::SelectZygiskRule(
        crlf_rules, 10195, "com.yg.storageisolation.peer", policy));
    EXPECT_EQ(yg::ClassifyProviderUri("content://media/external/images/media"), yg::ProviderKind::kMedia);
    {
        const std::string doc = "content://com.android.providers.media.documents/document/";
        EXPECT_EQ_STR(yg::MediaDocumentQueryUri(doc + "image%3A42"), "content://media/external/images/media/42");
        EXPECT_EQ_STR(yg::MediaDocumentQueryUri(doc + "video:0007"), "content://media/external/video/media/7");
        EXPECT_EQ_STR(yg::MediaDocumentQueryUri(doc + "audio%3a9?x=1"), "content://media/external/audio/media/9");
        EXPECT_EQ_STR(yg::MediaDocumentQueryUri(doc + "image:9223372036854775807"), "content://media/external/images/media/9223372036854775807");
        for (const auto* id : {"images_root", "images_bucket:42", "image:0", "image:-1", "image:+1",
                "image:9223372036854775808", "image:42/children", "image%3A42%2Fchildren", "image%3A42%00",
                "image%253A42", "image%3", "image:1:2"}) {
            EXPECT_TRUE(yg::MediaDocumentQueryUri(doc + id).empty());
        }
        EXPECT_TRUE(yg::MediaDocumentQueryUri("content://10@com.android.providers.media.documents/document/image:42").empty());
        EXPECT_TRUE(yg::MediaDocumentQueryUri("content://com.android.providers.media.documents.evil/document/image:42").empty());
        EXPECT_TRUE(yg::MediaDocumentQueryUri("content://com.android.providers.media.documents/tree/image:42/document/image:42").empty());
        EXPECT_EQ(yg::ClassifyProviderUri(doc + "image:42"), yg::ProviderKind::kMedia);
        pkg::IsolationPolicy restricted;
        restricted.add_whitelist_dirs("Pictures/Allowed");
        restricted.mutable_provider()->set_restrict_media(true);
        yg::ProviderRequest access;
        access.kind = yg::ProviderKind::kMedia;
        access.action = yg::ProviderAction::kOpen;
        access.uri = doc + "image:42";
        access.data_path = "/storage/emulated/0/Pictures/Allowed/a.png";
        EXPECT_TRUE(yg::EvaluateProviderRequest(restricted, access).allowed);
        access.data_path = "/storage/emulated/0/Pictures/Other/a.png";
        access.relative_path = "Pictures/Allowed";
        EXPECT_FALSE(yg::EvaluateProviderRequest(restricted, access).allowed);
        access.data_path = "/storage/emulated/10/Pictures/Allowed/a.png";
        EXPECT_FALSE(yg::EvaluateProviderRequest(restricted, access).allowed);
        access.data_path = "/storage/emulated/0/Pictures/Allowed/a.png";
        access.action = yg::ProviderAction::kQuery;
        EXPECT_TRUE(yg::EvaluateProviderRequest(restricted, access).allowed);
        access.action = yg::ProviderAction::kOpen;
        access.uri = doc + "image:0";
        EXPECT_FALSE(yg::EvaluateProviderRequest(restricted, access).allowed);
        access.uri = doc + "image:42";
        access.data_path.clear();
        EXPECT_TRUE(yg::EvaluateProviderRequest(restricted, access).allowed);
        access.relative_path.clear();
        EXPECT_FALSE(yg::EvaluateProviderRequest(restricted, access).allowed);
        restricted.mutable_provider()->set_restrict_media(false);
        EXPECT_FALSE(yg::EvaluateProviderRequest(restricted, access).allowed);
    }
    EXPECT_EQ(yg::ClassifyProviderUri("content://downloads/my_downloads"), yg::ProviderKind::kDownloads);
    EXPECT_EQ(yg::ClassifyProviderUri("content://example/private"), yg::ProviderKind::kNone);
    {
        pkg::IsolationPolicy filtered;
        EXPECT_EQ_STR(yg::ProviderDirectorySelection(filtered), "0");
        std::string combined;
        EXPECT_TRUE(yg::CombineMediaSelection("(_id = ?) OR name = 'a)b'", "0", &combined));
        EXPECT_EQ_STR(combined, "(0) AND ((_id = ?) OR name = 'a)b')");
        EXPECT_FALSE(yg::CombineMediaSelection("1) OR 1=1 --", "0", &combined));
        EXPECT_FALSE(yg::CombineMediaSelection("1 -- comment", "0", &combined));
        EXPECT_FALSE(yg::CombineMediaSelection("1 /* comment */", "0", &combined));
        EXPECT_FALSE(yg::CombineMediaSelection("name = 'unterminated", "0", &combined));
        EXPECT_FALSE(yg::CombineMediaSelection("1; SELECT 1", "0", &combined));
        filtered.add_whitelist_dirs("Pictures/O'Brien%_");
        filtered.add_whitelist_dirs("Pictures/O'Brien%_/");
        EXPECT_EQ_STR(yg::ProviderDirectorySelection(filtered),
                      "(substr(relative_path,1,length('Pictures/O''Brien%_/'))='Pictures/O''Brien%_/')");
        filtered.mutable_provider()->set_media_target_dir("Download/相册");
        EXPECT_TRUE(yg::ProviderDirectorySelection(filtered).find("Download/相册/") != std::string::npos);
        printf("MEDIA_SELECTION_TEST=%s\n", yg::ProviderDirectorySelection(filtered).c_str());
        filtered.clear_whitelist_dirs();
        filtered.mutable_provider()->set_media_target_dir("../escape");
        EXPECT_EQ_STR(yg::ProviderDirectorySelection(filtered), "0");
    }
    {
        pkg::IsolationPolicy wildcard;
        wildcard.set_user_id(0);
        wildcard.add_whitelist_dirs("Pictures/*");
        wildcard.add_whitelist_dirs("!Pictures/Private");
        wildcard.add_readonly_dirs("Music/*");
        wildcard.mutable_provider()->set_restrict_media(true);
        wildcard.mutable_provider()->set_restrict_downloads(true);
        EXPECT_TRUE(yg::ExternalStoragePathAllowed(
            wildcard, "/storage/emulated/0/Pictures/Public/photo.jpg"));
        EXPECT_FALSE(yg::ExternalStoragePathAllowed(
            wildcard, "/storage/emulated/0/Pictures/Private/photo.jpg"));
        EXPECT_TRUE(yg::ExternalStoragePathAllowed(
            wildcard, "/storage/emulated/0/Music/Album/song.flac"));
        EXPECT_TRUE(yg::ExternalStoragePathAllowed(
            wildcard, "/storage/emulated/0/Pictures", true));
        const auto selection = yg::ProviderDirectorySelection(wildcard);
        EXPECT_TRUE(selection.find(" GLOB ") != std::string::npos);
        EXPECT_TRUE(selection.find("NOT (") != std::string::npos);
        yg::ProviderRequest readonly_write;
        readonly_write.kind = yg::ProviderKind::kMedia;
        readonly_write.action = yg::ProviderAction::kInsert;
        readonly_write.relative_path = "Music/Album";
        EXPECT_FALSE(yg::EvaluateProviderRequest(wildcard, readonly_write).allowed);
        yg::ProviderRequest allowed_write;
        allowed_write.kind = yg::ProviderKind::kMedia;
        allowed_write.action = yg::ProviderAction::kInsert;
        allowed_write.relative_path = "Pictures/Public";
        EXPECT_TRUE(yg::EvaluateProviderRequest(wildcard, allowed_write).allowed);
    }
    {
        pkg::IsolationPolicy provider_policy;
        provider_policy.set_user_id(0);
        provider_policy.add_whitelist_dirs("DCIM");
        provider_policy.add_whitelist_dirs("Pictures");
        provider_policy.mutable_provider()->set_restrict_media(true);
        yg::ProviderRequest request;
        request.kind = yg::ProviderKind::kMedia;
        request.action = yg::ProviderAction::kQuery;
        request.uri = "content://media/external/images/media";
        EXPECT_TRUE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.uri = "content://media/external/video/media";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.uri = "content://media/external/video/media?note=/images/media";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.uri = "content://media/external/images_backup/media";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.uri = "content://media/external/unknown/images/media";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.uri = "content://media/external/images/media?note=/video/media";
        EXPECT_TRUE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
    }
    {
        pkg::IsolationPolicy provider_policy;
        provider_policy.set_user_id(0);
        provider_policy.add_whitelist_dirs("DCIM");
        provider_policy.mutable_provider()->set_restrict_media(true);
        provider_policy.mutable_provider()->set_media_target_dir("Pictures/MyApp");
        yg::ProviderRequest request;
        request.kind = yg::ProviderKind::kMedia;
        request.action = yg::ProviderAction::kInsert;
        request.uri = "content://media/external/images/media";
        request.relative_path = "DCIM/App";
        EXPECT_TRUE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.relative_path = "Movies/private.mp4";
        const auto redirect = yg::EvaluateProviderRequest(provider_policy, request);
        EXPECT_TRUE(redirect.allowed);
        EXPECT_TRUE(redirect.rewrite_target);
        EXPECT_EQ_STR(redirect.target, "Pictures/MyApp");
        request.relative_path = "../escape";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
    }
    {
        pkg::IsolationPolicy provider_policy;
        provider_policy.set_user_id(0);
        provider_policy.mutable_provider()->set_restrict_downloads(true);
        provider_policy.mutable_provider()->set_download_target_dir("Download/MyApp");
        yg::ProviderRequest request;
        request.kind = yg::ProviderKind::kDownloads;
        request.action = yg::ProviderAction::kInsert;
        request.uri = "content://downloads/my_downloads";
        request.destination_uri = "file:///storage/emulated/0/Pictures/file.zip";
        const auto redirect = yg::EvaluateProviderRequest(provider_policy, request);
        EXPECT_TRUE(redirect.allowed);
        EXPECT_TRUE(redirect.rewrite_target);
        EXPECT_EQ_STR(redirect.target,
                      "file:///storage/emulated/0/Download/MyApp/file.zip");
        request.destination_uri = "file:///storage/emulated/0/Download/file.zip";
        EXPECT_TRUE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        EXPECT_TRUE(yg::EvaluateProviderRequest(provider_policy, request).rewrite_target);
        request.destination_uri = "file:///storage/emulated/0/Download/MyApp/file.zip";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).rewrite_target);
        provider_policy.mutable_provider()->clear_download_target_dir();
        request.destination_uri = "file:///storage/emulated/0/Download/file.zip";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        provider_policy.add_whitelist_dirs("Download/Allowed");
        request.destination_uri = "file:///storage/emulated/0/Download/Allowed/file.zip";
        EXPECT_TRUE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.destination_uri = "file:///storage/emulated/0/Download/AllowedSibling/file.zip";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.destination_uri = "file:///storage/emulated/0/Pictures/../file.zip";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.destination_uri = "file:///storage/emulated/0/Download/Allowed/%2e%2e/private.zip";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.destination_uri = "file:///storage/emulated/0/Download/%41llowed/file.zip";
        EXPECT_TRUE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.destination_uri = "file:///storage/emulated/0/Download/Allowed/a%00.zip";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.destination_uri = "file:///storage/emulated/0/Download/Allowed/a%XZ.zip";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.relative_path = "Download/Allowed";
        request.destination_uri = "file:///storage/emulated/0/Pictures/private.zip";
        EXPECT_FALSE(yg::EvaluateProviderRequest(provider_policy, request).allowed);
        request.relative_path.clear();
        provider_policy.mutable_provider()->set_download_target_dir("Download/My App");
        request.destination_uri = "file:///storage/emulated/0/Pictures/a%23b%25c.zip";
        EXPECT_EQ_STR(yg::EvaluateProviderRequest(provider_policy, request).target,
                      "file:///storage/emulated/0/Download/My%20App/a%23b%25c.zip");
    }
    yg::core::procfs::ProcessIdentity identity;
    {
        const std::string root = "content://com.android.externalstorage.documents/";
        EXPECT_EQ(yg::ClassifyProviderUri(root + "document/primary%3ADownload"), yg::ProviderKind::kExternalStorage);
        EXPECT_EQ(yg::ClassifyProviderUri("content://10@com.android.externalstorage.documents/document/primary%3A"), yg::ProviderKind::kExternalStorage);
        EXPECT_TRUE(yg::IsExternalStorageDocumentUri("content://com.android.externalstorage%2Edocuments/document/primary%3A"));
        EXPECT_FALSE(yg::IsExternalStorageDocumentUri("content://com.android.externalstorage.documents.evil/document/primary%3A"));
        EXPECT_TRUE(yg::IsExternalStorageListingUri(root + "root", 0));
        EXPECT_TRUE(yg::IsExternalStorageListingUri(root + "document/primary%3ADownload/children", 0));
        EXPECT_TRUE(yg::IsExternalStorageListingUri(root + "tree/primary%3ADownload/document/primary%3ADownload%2FAllowed/children", 0));
        EXPECT_TRUE(yg::IsExternalStorageListingUri(root + "root/primary/search?query=x", 0));
        EXPECT_TRUE(yg::IsExternalStorageListingUri(root + "root/primary/recent", 0));
        EXPECT_FALSE(yg::IsExternalStorageListingUri(root + "document/primary%3ADownload/children_extra", 0));
        EXPECT_FALSE(yg::IsExternalStorageListingUri(root + "root/ABCD-1234/search", 0));
        EXPECT_FALSE(yg::IsExternalStorageListingUri("content://10@com.android.externalstorage.documents/root", 0));
        std::string path;
        EXPECT_TRUE(yg::PrimaryStorageDocumentIdPath("primary:Download/Literal%2FName", 0, &path));
        EXPECT_EQ_STR(path, "/storage/emulated/0/Download/Literal%2FName");
        pkg::IsolationPolicy rule;
        rule.add_whitelist_dirs("Download/Allowed");
        EXPECT_TRUE(yg::ExternalStoragePathAllowed(rule, "/storage/emulated/0/Download/Allowed/file.bin"));
        EXPECT_FALSE(yg::ExternalStoragePathAllowed(rule, "/storage/emulated/0/Download/Other/file.bin"));
        EXPECT_FALSE(yg::ExternalStoragePathAllowed(rule, "/storage/emulated/10/Download/Allowed/file.bin"));
        EXPECT_FALSE(yg::ExternalStoragePathAllowed(rule, "/storage/emulated/0/Download/Allowed/../Other"));
        EXPECT_TRUE(yg::ExternalStoragePathAllowed(rule, "/storage/emulated/0", true));
        EXPECT_TRUE(yg::ExternalStoragePathAllowed(rule, "/storage/emulated/0/Download", true));
        EXPECT_FALSE(yg::ExternalStoragePathAllowed(rule, "/storage/emulated/0/Download"));
        EXPECT_FALSE(yg::ExternalStoragePathAllowed(rule, "/storage/emulated/0/Download/AllowedSibling", true));
        rule.mutable_provider()->set_download_target_dir("Download/Other");
        EXPECT_FALSE(yg::ExternalStoragePathAllowed(rule, "/storage/emulated/0/Download/Other/file.bin"));
        EXPECT_TRUE(yg::ProviderDescriptorAllowed(rule, yg::ProviderKind::kExternalStorage, "/data/media/0/Download/Allowed/file.bin"));
        yg::ProviderRequest request;
        request.kind = yg::ProviderKind::kExternalStorage;
        request.action = yg::ProviderAction::kOpen;
        request.uri = root + "document/primary%3ADownload%2FAllowed%2Ffile.bin";
        EXPECT_TRUE(yg::EvaluateProviderRequest(rule, request).allowed);
        request.uri = root + "document/primary%3ADownload%2FOther%2Ffile.bin";
        EXPECT_FALSE(yg::EvaluateProviderRequest(rule, request).allowed);
        request.action = yg::ProviderAction::kGetType;
        EXPECT_FALSE(yg::EvaluateProviderRequest(rule, request).allowed);
        request.action = yg::ProviderAction::kQuery;
        request.uri = root + "document/primary%3ADownload";
        EXPECT_TRUE(yg::EvaluateProviderRequest(rule, request).allowed);
        request.action = yg::ProviderAction::kDelete;
        EXPECT_FALSE(yg::EvaluateProviderRequest(rule, request).allowed);
        request.action = yg::ProviderAction::kQuery;
        request.uri = root + "document/primary%3ADownload/children";
        EXPECT_FALSE(yg::EvaluateProviderRequest(rule, request).allowed);
        request.query_filtered = true;
        EXPECT_TRUE(yg::EvaluateProviderRequest(rule, request).allowed);
        request.uri = "content://10@com.android.externalstorage.documents/document/primary%3ADownload/children";
        EXPECT_FALSE(yg::EvaluateProviderRequest(rule, request).allowed);
    }
    {
        const std::string root = "content://com.android.externalstorage.documents/";
        std::string path;
        EXPECT_TRUE(yg::PrimaryStorageDocumentPath(root + "document/primary%3ADownload%2Ffile.bin", 0, &path));
        EXPECT_EQ_STR(path, "/storage/emulated/0/Download/file.bin");
        EXPECT_TRUE(yg::PrimaryStorageDocumentPath(root + "document/primary%3A", 10, &path));
        EXPECT_EQ_STR(path, "/storage/emulated/10");
        EXPECT_TRUE(yg::PrimaryStorageDocumentPath(root + "tree/primary%3ADownload", 0, &path));
        EXPECT_EQ_STR(path, "/storage/emulated/0/Download");
        const auto tree = root + "tree/primary%3ADownload%2FAllowed/document/";
        EXPECT_TRUE(yg::PrimaryStorageDocumentPath(tree + "primary%3ADownload%2FAllowed%2Ffile.bin", 0, &path));
        EXPECT_EQ_STR(path, "/storage/emulated/0/Download/Allowed/file.bin");
        EXPECT_TRUE(yg::PrimaryStorageDocumentPath(root + "tree/primary%3A/document/primary%3ADownload%2Ffile.bin", 0, &path));
        EXPECT_FALSE(yg::PrimaryStorageDocumentPath(tree + "primary%3ADownload%2FOther%2Ffile.bin", 0, &path));
        EXPECT_FALSE(yg::PrimaryStorageDocumentPath(tree + "primary%3ADownload%2FAllowedSibling%2Ffile.bin", 0, &path));
        EXPECT_TRUE(yg::PrimaryStorageDocumentPath(root + "document/primary%3APictures%2F%E7%9B%B8%E5%86%8C%2Fa.png?x=1", 0, &path));
        EXPECT_EQ_STR(path, "/storage/emulated/0/Pictures/相册/a.png");
        EXPECT_TRUE(yg::PrimaryStorageDocumentPath(root + "document/primary%3ADownload%2Fa%252Fb%23c%3Fd.bin", 0, &path));
        EXPECT_EQ_STR(path, "/storage/emulated/0/Download/a%2Fb#c?d.bin");
        EXPECT_TRUE(yg::PrimaryStorageDocumentPath("content://10@com.android.externalstorage.documents/document/primary%3ADownload", 10, &path));
        EXPECT_EQ_STR(path, "/storage/emulated/10/Download");
        EXPECT_FALSE(yg::PrimaryStorageDocumentPath("content://10@com.android.externalstorage.documents/document/primary%3ADownload", 0, &path));
        EXPECT_FALSE(yg::PrimaryStorageDocumentPath("content://com.android.externalstorage.documents.evil/document/primary%3ADownload", 0, &path));
        for (const auto* suffix : {"document/primary%3ADownload%2F..%2Ffile.bin", "document/primary%3ADownload%2F%2e%2e%2Ffile.bin",
                "document/primary%3A%2FDownload", "document/primary%3ADownload%2F%2Ffile.bin", "document/primary%3ADownload%2F.%2Ffile.bin",
                "document/primary%3ADownload%2F", "document/primary%3ADownload%00", "document/primary%3ADownload%ZZ",
                "document/primary%3ADownload%2Ffile.bin/children", "document/primary:Download/file.bin", "document/ABCD-1234%3ADownload",
                "document/home%3ADownload", "root/primary", "tree/primary%3ADownload/document/ABCD-1234%3ADownload%2Ffile.bin"}) {
            path = "stale";
            EXPECT_FALSE(yg::PrimaryStorageDocumentPath(root + suffix, 0, &path));
            EXPECT_TRUE(path.empty());
        }
        EXPECT_FALSE(yg::PrimaryStorageDocumentPath(root + "document/primary%3ADownload", -1, &path));
        EXPECT_FALSE(yg::PrimaryStorageDocumentPath(root + "document/primary%3ADownload", 0, nullptr));
    }
    {
        const std::string root = "content://com.android.providers.media.documents/";
        EXPECT_TRUE(yg::IsMediaDocumentListingUri(root + "document/images_root/children"));
        EXPECT_TRUE(yg::IsMediaDocumentListingUri(root + "document/images_bucket%3A-123/children"));
        EXPECT_TRUE(yg::IsMediaDocumentListingUri(root + "root/videos_root/recent"));
        EXPECT_TRUE(yg::IsMediaDocumentListingUri(root + "root/audio_root/search?query=x"));
        EXPECT_FALSE(yg::IsMediaDocumentListingUri(root + "document/image%3A1/children"));
        EXPECT_FALSE(yg::IsMediaDocumentListingUri(root + "root/images_root/recent_extra"));
        EXPECT_FALSE(yg::IsMediaDocumentListingUri(root + "document/images_root%2Fbad/children"));
        EXPECT_FALSE(yg::IsMediaDocumentListingUri(root + "document/images_bucket%3A1%00/children"));
        EXPECT_FALSE(yg::IsMediaDocumentListingUri("content://evil/document/images_root/children"));
        pkg::IsolationPolicy policy;
        policy.add_whitelist_dirs("Pictures/Allowed");
        std::string uri, selection;
        EXPECT_TRUE(yg::MediaDocumentDirectoryQuery("images_bucket:-123", policy, &uri, &selection));
        EXPECT_EQ_STR(uri, "content://media/external/images/media");
        EXPECT_TRUE(selection.find("bucket_id=-123") != std::string::npos);
        EXPECT_TRUE(selection.find("Pictures/Allowed/") != std::string::npos);
        EXPECT_TRUE(yg::MediaDocumentDirectoryQuery("artist:42", policy, &uri, &selection));
        EXPECT_TRUE(selection.find("artist_id=42") != std::string::npos);
        EXPECT_TRUE(yg::MediaDocumentDirectoryQuery("album:7", policy, &uri, &selection));
        EXPECT_TRUE(selection.find("album_id=7") != std::string::npos);
        EXPECT_TRUE(yg::MediaDocumentDirectoryQuery("documents_root", policy, &uri, &selection));
        EXPECT_TRUE(selection.find("media_type=6") != std::string::npos);
        for (const auto& id : {"images_root:1", "images_bucket:", "images_bucket:1 OR 1", "images_bucket:9223372036854775808", "artist:1/children", "image:1"}) {
            EXPECT_FALSE(yg::MediaDocumentDirectoryQuery(id, policy, &uri, &selection));
        }
        EXPECT_EQ_STR(yg::MediaDocumentQueryUri(root + "document/document%3A42"), "content://media/external/file/42");
        EXPECT_EQ_STR(yg::MediaDocumentDirectoryId(root + "document/images_bucket%3A-123"), "images_bucket:-123");
        EXPECT_TRUE(yg::MediaDocumentDirectoryId(root + "document/images_root/children").empty());
        EXPECT_TRUE(yg::MediaDocumentDirectoryId(root + "document/image:1").empty());
        EXPECT_TRUE(yg::MediaDocumentDirectoryId(root + "document/images_bucket%3A1%2Fbad").empty());
        policy.mutable_provider()->set_restrict_media(true);
        yg::ProviderRequest metadata;
        metadata.kind = yg::ProviderKind::kMedia;
        metadata.uri = root + "root";
        EXPECT_TRUE(yg::EvaluateProviderRequest(policy, metadata).allowed);
        metadata.uri = root + "document/images_root";
        EXPECT_FALSE(yg::EvaluateProviderRequest(policy, metadata).allowed);
        metadata.query_filtered = true;
        EXPECT_TRUE(yg::EvaluateProviderRequest(policy, metadata).allowed);
        metadata.action = yg::ProviderAction::kDelete;
        EXPECT_FALSE(yg::EvaluateProviderRequest(policy, metadata).allowed);
    }
    {
        pkg::IsolationPolicy downloads;
        downloads.mutable_provider()->set_restrict_downloads(true);
        downloads.mutable_provider()->set_download_target_dir("Download/Private");
        printf("DOWNLOAD_SELECTION_TEST=%s\n", yg::ProviderDirectorySelection(downloads, yg::ProviderKind::kDownloads).c_str());
        yg::ProviderRequest query;
        query.kind = yg::ProviderKind::kDownloads; query.action = yg::ProviderAction::kQuery;
        query.uri = "content://downloads/my_downloads";
        EXPECT_FALSE(yg::EvaluateProviderRequest(downloads, query).allowed);
        query.query_filtered = true;
        EXPECT_TRUE(yg::EvaluateProviderRequest(downloads, query).allowed);
        query.action = yg::ProviderAction::kDelete;
        EXPECT_TRUE(yg::EvaluateProviderRequest(downloads, query).allowed);
        query.query_filtered = false;
        EXPECT_FALSE(yg::EvaluateProviderRequest(downloads, query).allowed);
        query.query_filtered = true;
        query.uri = "content://downloads/my_downloads/34/headers";
        EXPECT_FALSE(yg::EvaluateProviderRequest(downloads, query).allowed);
        EXPECT_TRUE(yg::ProviderDescriptorAllowed(downloads, yg::ProviderKind::kDownloads, "/storage/emulated/0/Download/Private/file.bin"));
        EXPECT_FALSE(yg::ProviderDescriptorAllowed(downloads, yg::ProviderKind::kDownloads, "/storage/emulated/0/Download/Other/file.bin"));
        EXPECT_FALSE(yg::ProviderDescriptorAllowed(downloads, yg::ProviderKind::kDownloads, "/data/media/10/Download/Private/file.bin"));
        downloads.add_whitelist_dirs("Pictures/Allowed");
        EXPECT_TRUE(yg::ProviderDescriptorAllowed(downloads, yg::ProviderKind::kDownloads, "/data/media/0/Pictures/Allowed/file.bin"));
        EXPECT_FALSE(yg::ProviderDescriptorAllowed(downloads, yg::ProviderKind::kDownloads, "/data/media/0/Pictures/AllowedSibling/file.bin"));
    }
    {
        pkg::IsolationPolicy access;
        access.add_whitelist_dirs("Pictures/Allowed");
        access.mutable_provider()->set_restrict_media(true);
        yg::ProviderRequest open;
        open.kind = yg::ProviderKind::kMedia; open.action = yg::ProviderAction::kOpen;
        open.uri = "content://media/external/images/media/1";
        EXPECT_FALSE(yg::EvaluateProviderRequest(access, open).allowed);
        open.relative_path = "Pictures/Allowed/nested/";
        EXPECT_TRUE(yg::EvaluateProviderRequest(access, open).allowed);
        EXPECT_TRUE(yg::ProviderDescriptorAllowed(access, yg::ProviderKind::kMedia, "/storage/emulated/0/Pictures/Allowed/a.jpg"));
        EXPECT_TRUE(yg::ProviderDescriptorAllowed(access, yg::ProviderKind::kMedia, "/data/media/0/Pictures/Allowed/a.jpg"));
        EXPECT_TRUE(yg::ProviderDescriptorAllowed(access, yg::ProviderKind::kMedia, "/mnt/user/0/emulated/0/Pictures/Allowed/a.jpg"));
        EXPECT_FALSE(yg::ProviderDescriptorAllowed(access, yg::ProviderKind::kMedia, "/data/media/10/Pictures/Allowed/a.jpg"));
        EXPECT_FALSE(yg::ProviderDescriptorAllowed(access, yg::ProviderKind::kMedia, "/data/media/0/Pictures/AllowedSibling/a.jpg"));
        EXPECT_TRUE(yg::ProviderDescriptorAllowed(access, yg::ProviderKind::kMedia, "/data/media/0/Pictures/Allowed/a.jpg (deleted)"));
        EXPECT_FALSE(yg::ProviderDescriptorAllowed(access, yg::ProviderKind::kMedia, "/data/media/0/Pictures/Other/a.jpg (deleted)"));
        EXPECT_FALSE(yg::ProviderDescriptorAllowed(access, yg::ProviderKind::kMedia, "pipe:[123]"));
        open.relative_path = "Pictures/AllowedSibling/";
        EXPECT_FALSE(yg::EvaluateProviderRequest(access, open).allowed);
        open.relative_path = "Pictures/Allowed/../Other/";
        EXPECT_FALSE(yg::EvaluateProviderRequest(access, open).allowed);
        open.relative_path = "Download/Saved/";
        access.mutable_provider()->set_media_target_dir("Download/Saved");
        EXPECT_TRUE(yg::EvaluateProviderRequest(access, open).allowed);
    }
    {
        const std::string authority = "content://com.android.providers.downloads.documents/";
        std::string path;
        EXPECT_TRUE(yg::DownloadDocumentPath(authority + "document/raw%3A%2Fstorage%2Femulated%2F0%2FDownload%2Ffile.txt", 0, &path));
        EXPECT_EQ_STR(path, "/storage/emulated/0/Download/file.txt");
        EXPECT_FALSE(yg::DownloadDocumentPath(authority + "document/raw%3A%2Fstorage%2Femulated%2F10%2FDownload%2Ffile.txt", 0, &path));
        EXPECT_FALSE(yg::DownloadDocumentPath(authority + "document/raw%3A%2Fstorage%2Femulated%2F0%2FDownload%2F%2e%2e%2Ffile.txt", 0, &path));
        EXPECT_FALSE(yg::DownloadDocumentPath(authority + "document/raw%3A%2Fstorage%2Femulated%2F0%2FDownload%2Fbad%00.txt", 0, &path));
        EXPECT_FALSE(yg::DownloadDocumentPath(authority + "document/42", 0, &path));
        EXPECT_FALSE(yg::DownloadDocumentPath(authority + "document/msf%3A42", 0, &path));
        EXPECT_FALSE(yg::DownloadDocumentPath(authority + "document/raw%3A%2Fstorage%2Femulated%2F0%2FDownload/children", 0, &path));
        const std::string tree = authority + "tree/raw%3A%2Fstorage%2Femulated%2F0%2FDownload%2FAllowed/document/";
        EXPECT_TRUE(yg::DownloadDocumentPath(tree + "raw%3A%2Fstorage%2Femulated%2F0%2FDownload%2FAllowed%2Ffile.txt", 0, &path));
        EXPECT_FALSE(yg::DownloadDocumentPath(tree + "raw%3A%2Fstorage%2Femulated%2F0%2FDownload%2FAllowed_%2Ffile.txt", 0, &path));
        EXPECT_FALSE(yg::DownloadDocumentPath(tree + "raw%3A%2Fstorage%2Femulated%2F0%2FDownload%2FOther%2Ffile.txt", 0, &path));
        EXPECT_EQ_STR(yg::DownloadDocumentQueryUri(authority + "document/42"), "content://downloads/all_downloads/42");
        EXPECT_EQ_STR(yg::DownloadDocumentQueryUri(authority + "document/msf%3A42"), "content://media/external/downloads/42");
        EXPECT_EQ_STR(yg::DownloadDocumentQueryUri(authority + "document/00042"), "content://downloads/all_downloads/42");
        for (const auto& id : {"0", "-1", "9223372036854775808", "msd%3A42", "msf%3A4%2F2", "42/children", "42%00", "%ZZ", "raw%3A%2Fstorage%2Femulated%2F0%2FDownload"}) {
            EXPECT_TRUE(yg::DownloadDocumentQueryUri(authority + "document/" + id).empty());
        }
        EXPECT_EQ_STR(yg::DownloadQueryUri("42"), "content://downloads/all_downloads/42");
        EXPECT_EQ_STR(yg::DownloadQueryUri("msf:42"), "content://media/external/downloads/42");
        EXPECT_TRUE(yg::DownloadQueryUri("raw:/storage/emulated/0/Download").empty());
        EXPECT_TRUE(yg::IsDocumentListingUri(authority + "tree/raw%3A%2Fstorage%2Femulated%2F0%2FDownload/document/raw%3A%2Fstorage%2Femulated%2F0%2FDownload/children"));
        EXPECT_TRUE(yg::IsDocumentListingUri("content://downloads/root/downloads/search?query=x"));
        EXPECT_TRUE(yg::IsDocumentListingUri("content://downloads/root/downloads/recent"));
        EXPECT_FALSE(yg::IsDocumentListingUri(authority + "document/42"));
        EXPECT_FALSE(yg::IsDocumentListingUri(authority + "tree/raw%3A%2Fstorage%2Femulated%2F0%2FDownload/document/raw%3A%2Fstorage%2Femulated%2F0%2FDownload%2Ffile.txt"));
        EXPECT_FALSE(yg::IsDocumentListingUri("content://downloads/my_downloads"));
        pkg::IsolationPolicy listing_policy;
        listing_policy.mutable_provider()->set_restrict_downloads(true);
        listing_policy.add_whitelist_dirs("Download/Allowed");
        EXPECT_TRUE(yg::DownloadRawDirectoryAllowed("raw:/storage/emulated/0/Download/Allowed", listing_policy));
        EXPECT_FALSE(yg::DownloadRawDirectoryAllowed("raw:/storage/emulated/0/Download/Other", listing_policy));
        EXPECT_FALSE(yg::DownloadRawDirectoryAllowed("42", listing_policy));
        EXPECT_TRUE(yg::DownloadDirectoryVisible("raw:/storage/emulated/0/Download", listing_policy));
        EXPECT_TRUE(yg::DownloadDirectoryVisible("raw:/storage/emulated/0/Download/Allowed/Sub", listing_policy));
        EXPECT_FALSE(yg::DownloadDirectoryVisible("raw:/storage/emulated/0/Download/AllowedSibling", listing_policy));
        EXPECT_FALSE(yg::DownloadDirectoryVisible("raw:/storage/emulated/10/Download", listing_policy));
        EXPECT_FALSE(yg::DownloadRawDirectoryAllowed("raw:/storage/emulated/0/Download", listing_policy));
        listing_policy.add_whitelist_dirs("Download/Literal%2FName");
        EXPECT_TRUE(yg::DownloadRawDirectoryAllowed("raw:/storage/emulated/0/Download/Literal%2FName", listing_policy));
        EXPECT_FALSE(yg::DownloadRawDirectoryAllowed("raw:/storage/emulated/0/Download/Literal/Name", listing_policy));
        yg::ProviderRequest root_metadata;
        root_metadata.kind = yg::ProviderKind::kDownloads;
        root_metadata.uri = authority + "document/downloads";
        EXPECT_TRUE(yg::EvaluateProviderRequest(listing_policy, root_metadata).allowed);
        root_metadata.action = yg::ProviderAction::kDelete;
        EXPECT_FALSE(yg::EvaluateProviderRequest(listing_policy, root_metadata).allowed);
        const auto tree_only = authority + "tree/raw%3A%2Fstorage%2Femulated%2F0%2FDownload%2FAllowed";
        EXPECT_FALSE(yg::DownloadDocumentPath(tree_only, 0, &path));
        EXPECT_TRUE(yg::IsDocumentListingUri(authority + "document/raw%3A%2Fstorage%2Femulated%2F0%2FDownload/children"));
        EXPECT_FALSE(yg::IsDocumentListingUri(authority + "document/42/children_extra"));
        EXPECT_TRUE(yg::DownloadDocumentIdAllowed(nullptr, "raw:/storage/emulated/0/Download/Allowed/file.txt", listing_policy));
        EXPECT_FALSE(yg::DownloadDocumentIdAllowed(nullptr, "raw:/storage/emulated/0/Download/Other/file.txt", listing_policy));
        yg::test_provider_path = "/storage/emulated/0/Download/Other";
        EXPECT_FALSE(yg::DownloadDirectoryAllowed(nullptr, "42", listing_policy));
        yg::test_provider_path = "/storage/emulated/0/Download/Allowed";
        EXPECT_TRUE(yg::DownloadDirectoryAllowed(nullptr, "42", listing_policy));
        yg::test_provider_path = "/storage/emulated/10/Download/Allowed";
        EXPECT_FALSE(yg::DownloadDirectoryAllowed(nullptr, "42", listing_policy));
        yg::test_provider_path.clear();
    {
        pkg::IsolationPolicy policy;
        policy.set_user_id(0);
        policy.add_whitelist_dirs("Download/Allowed");
        policy.mutable_provider()->set_restrict_downloads(true);
        const std::string root = "content://com.android.providers.downloads.documents/root/downloads";
        EXPECT_TRUE(yg::IsDocumentListingUri(root + "/children?uri=raw%3A%2Fstorage%2Femulated%2F0%2FDownload%2FAllowed"));
        EXPECT_TRUE(yg::IsDocumentListingUri(root + "/search?query=a"));
        EXPECT_TRUE(yg::IsDocumentListingUri(root + "/recent"));
        EXPECT_TRUE(yg::IsDocumentListingUri("content://com.android.providers.downloads.documents/root/root/recent"));
        EXPECT_FALSE(yg::IsDocumentListingUri("content://com.android.providers.downloads.documents/root/root/recent_extra"));
        EXPECT_TRUE(yg::IsDocumentListingUri(root));
        EXPECT_FALSE(yg::IsDocumentListingUri("content://com.android.providers.downloads.documents/document/42"));
        EXPECT_FALSE(yg::IsDocumentListingUri("content://com.android.providers.downloads.documents/my_downloads"));
        EXPECT_FALSE(yg::IsDocumentListingUri("content://downloads/my_downloads"));
        EXPECT_TRUE(yg::ProviderDirectorySelection(policy, yg::ProviderKind::kDownloads).find("Download/Allowed/") != std::string::npos);
    }
    {
        pkg::IsolationPolicy policy;
        policy.set_package_name("com.example.app");
        policy.set_user_id(0);
        policy.add_whitelist_dirs("Pictures");
        policy.add_whitelist_dirs("Download");

        // Disabled by default.
        EXPECT_FALSE(yg::EvaluateHiddenDirRedirect(
            policy, "/storage/emulated/0", "/storage/emulated/0/Pictures/.cache",
            yg::HiddenPathOp::kMkdir).should_redirect);

        policy.set_redirect_hidden_dirs(true);

        // Creating a hidden subdirectory inside a whitelisted public dir redirects.
        auto d = yg::EvaluateHiddenDirRedirect(
            policy, "/storage/emulated/0", "/storage/emulated/0/Pictures/.cache",
            yg::HiddenPathOp::kMkdir);
        EXPECT_TRUE(d.should_redirect);
        EXPECT_FALSE(d.only_if_redirected_exists);
        EXPECT_EQ_STR(d.target_path, "/storage/emulated/0/.yg-hidden/Pictures/.cache");

        // Accessing files inside a hidden subdirectory always redirects.
        d = yg::EvaluateHiddenDirRedirect(
            policy, "/storage/emulated/0", "/storage/emulated/0/Download/.tmp/a.bin",
            yg::HiddenPathOp::kGeneral);
        EXPECT_TRUE(d.should_redirect);
        EXPECT_FALSE(d.only_if_redirected_exists);
        EXPECT_EQ_STR(d.target_path, "/storage/emulated/0/.yg-hidden/Download/.tmp/a.bin");

        // General op on trailing dot segment marks only_if_redirected_exists so
        // ordinary hidden files are not hijacked while redirected dirs still resolve.
        d = yg::EvaluateHiddenDirRedirect(
            policy, "/storage/emulated/0", "/storage/emulated/0/Pictures/.cache",
            yg::HiddenPathOp::kGeneral);
        EXPECT_TRUE(d.should_redirect);
        EXPECT_TRUE(d.only_if_redirected_exists);
        EXPECT_EQ_STR(d.target_path, "/storage/emulated/0/.yg-hidden/Pictures/.cache");

        // Exempt entries, non-hidden paths, non-whitelisted dirs, top-level dirs,
        // app-private dirs, and already-redirected paths must not redirect.
        EXPECT_FALSE(yg::EvaluateHiddenDirRedirect(
            policy, "/storage/emulated/0", "/storage/emulated/0/Pictures/.nomedia",
            yg::HiddenPathOp::kMkdir).should_redirect);
        EXPECT_FALSE(yg::EvaluateHiddenDirRedirect(
            policy, "/storage/emulated/0", "/storage/emulated/0/Pictures/.RENAME_TMP/a.jpg",
            yg::HiddenPathOp::kGeneral).should_redirect);
        EXPECT_FALSE(yg::EvaluateHiddenDirRedirect(
            policy, "/storage/emulated/0", "/storage/emulated/0/Pictures/Album/a.jpg",
            yg::HiddenPathOp::kGeneral).should_redirect);
        EXPECT_FALSE(yg::EvaluateHiddenDirRedirect(
            policy, "/storage/emulated/0", "/storage/emulated/0/DCIM/.cache",
            yg::HiddenPathOp::kMkdir).should_redirect);
        EXPECT_FALSE(yg::EvaluateHiddenDirRedirect(
            policy, "/storage/emulated/0", "/storage/emulated/0/.SLOGAN",
            yg::HiddenPathOp::kMkdir).should_redirect);
        EXPECT_FALSE(yg::EvaluateHiddenDirRedirect(
            policy, "/storage/emulated/0", "/storage/emulated/0/.yg-hidden/Pictures/.cache",
            yg::HiddenPathOp::kMkdir).should_redirect);
        EXPECT_FALSE(yg::EvaluateHiddenDirRedirect(
            policy, "/storage/emulated/0",
            "/storage/emulated/0/Android/data/com.example.app/.cache",
            yg::HiddenPathOp::kMkdir).should_redirect);
    }
    }
    EXPECT_TRUE(yg::posix::ReadProcessIdentity(getpid(), identity));
    yg::posix::MountServiceConfig config;
    config.data_root = "/data/local/tmp/zygisk-guard-" + std::to_string(getpid());
    yg::posix::MountService service(config);
    pkg::ApplyIsolationRequest request;
    request.set_target_pid(getpid());
    request.mutable_policy()->set_package_name("com.example.app");
    for (int field = 0; field < 3; ++field) {
        auto wrong = identity;
        if (field == 0) ++wrong.uid;
        if (field == 1) ++wrong.starttime;
        if (field == 2) ++wrong.ns_inode;
        const auto reply = service.Apply(request, &wrong);
        EXPECT_EQ(reply.state(), pkg::TRANSACTION_UNKNOWN);
        EXPECT_EQ_STR(reply.error(), "zygisk target identity changed");
        struct stat st{};
        EXPECT_TRUE(stat(config.data_root.c_str(), &st) < 0);
    }
    printf("%d checks, %d failures\n", yg::tests::check_count(), yg::tests::failure_count());
    return yg::tests::failure_count() ? 1 : 0;
}
