// SPDX-License-Identifier: Apache-2.0
#include "posix/manager_service.h"
#include "posix/isolation_stats.h"
#include "core/protocol.h"
#include "test_harness.h"
#include <filesystem>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>
namespace pkg = yg::storage_isolation::v1;
namespace fs = std::filesystem;
namespace {
void Put(const std::string& path, const std::string& contents) { std::ofstream(path, std::ios::binary) << contents; }
pkg::Envelope Call(yg::core::Dispatcher& dispatcher, pkg::MsgType type, const google::protobuf::MessageLite* payload = nullptr) {
    pkg::Envelope request;
    request.set_protocol_version(1);
    request.set_request_id(42);
    request.set_type(type);
    if (payload) request.set_payload(payload->SerializeAsString());
    return dispatcher.Dispatch(request);
}
}
int main() {
    char pattern[] = "/data/local/tmp/manager-test-XXXXXX";
    char* created = mkdtemp(pattern);
    EXPECT_TRUE(created != nullptr);
    if (!created) return 1;
    const std::string base = created;
    yg::core::Dispatcher dispatcher;
    yg::posix::RegisterManagerHandlers(dispatcher, base);
    auto settings_response = Call(dispatcher, pkg::MSG_MANAGER_SETTINGS);
    EXPECT_EQ(settings_response.status(), pkg::STATUS_OK);
    pkg::ManagerSettings settings;
    EXPECT_TRUE(settings.ParseFromString(settings_response.payload())); EXPECT_FALSE(settings.start_at_boot());
    settings.set_early_start(true); settings.set_manager_uid(19999);
    settings_response = Call(dispatcher, pkg::MSG_MANAGER_SAVE_SETTINGS, &settings);
    EXPECT_EQ(settings_response.status(), pkg::STATUS_OK);
    EXPECT_TRUE(settings.ParseFromString(settings_response.payload())); EXPECT_EQ(settings.manager_uid(), 0);
    settings_response = Call(dispatcher, pkg::MSG_MANAGER_SETTINGS);
    pkg::ManagerSettings saved;
    EXPECT_TRUE(saved.ParseFromString(settings_response.payload())); EXPECT_TRUE(saved.early_start());
    settings.set_restore_monitor(true);
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_SAVE_SETTINGS, &settings).status(), pkg::STATUS_BAD_REQUEST);
    settings.set_restore_monitor(false); settings.set_start_at_boot(true);
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_SAVE_SETTINGS, &settings).status(), pkg::STATUS_BAD_REQUEST);
    auto response = Call(dispatcher, pkg::MSG_MANAGER_RULES);
    EXPECT_EQ(response.status(), pkg::STATUS_OK);
    pkg::ManagerRules current;
    EXPECT_TRUE(current.ParseFromString(response.payload()));
    EXPECT_TRUE(current.raw().empty());
    pkg::ManagerSaveRules save;
    auto* rule = save.add_rules();
    rule->set_uid(10192);
    rule->mutable_policy()->set_package_name("com.example.app");
    rule->mutable_policy()->add_whitelist_dirs("DCIM");
    response = Call(dispatcher, pkg::MSG_MANAGER_SAVE_RULES, &save);
    EXPECT_EQ(response.status(), pkg::STATUS_OK);
    EXPECT_TRUE(current.ParseFromString(response.payload()));
    EXPECT_EQ_STR(current.raw(), "10192 com.example.app DCIM\n");
    struct stat st{};
    EXPECT_EQ(stat((base + "/zygisk.rules").c_str(), &st), 0);
    EXPECT_EQ(st.st_mode & 0777, 0600u);
    EXPECT_EQ(st.st_uid, 0u);
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_SAVE_RULES, &save).status(), pkg::STATUS_BAD_REQUEST);
    save.set_expected_raw(current.raw());
    auto invalid = save;
    invalid.mutable_rules(0)->set_uid(0);
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_SAVE_RULES, &invalid).status(), pkg::STATUS_BAD_REQUEST);
    invalid = save;
    invalid.mutable_rules(0)->mutable_policy()->set_user_id(1);
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_SAVE_RULES, &invalid).status(), pkg::STATUS_BAD_REQUEST);
    for (const auto& bad : {"../escape", "a\tb", "a//b", "/absolute", ".yg-secret"}) {
        invalid = save;
        invalid.mutable_rules(0)->mutable_policy()->set_whitelist_dirs(0, bad);
        EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_SAVE_RULES, &invalid).status(), pkg::STATUS_BAD_REQUEST);
    }
    invalid = save;
    *invalid.add_rules() = invalid.rules(0);
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_SAVE_RULES, &invalid).status(), pkg::STATUS_BAD_REQUEST);
    invalid = save;
    invalid.mutable_rules(0)->mutable_policy()->add_whitelist_dirs("DCIM");
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_SAVE_RULES, &invalid).status(), pkg::STATUS_BAD_REQUEST);
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_RULES, &save).status(), pkg::STATUS_BAD_REQUEST);
    chmod((base + "/zygisk.rules").c_str(), 0666);
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_RULES).status(), pkg::STATUS_BAD_REQUEST);
    chmod((base + "/zygisk.rules").c_str(), 0600);
    fs::rename(base + "/zygisk.rules", base + "/rules.saved");
    symlink((base + "/rules.saved").c_str(), (base + "/zygisk.rules").c_str());
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_RULES).status(), pkg::STATUS_BAD_REQUEST);
    fs::remove(base + "/zygisk.rules");
    fs::rename(base + "/rules.saved", base + "/zygisk.rules");
    Put(base + "/zygisk.rules", "malformed\n");
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_RULES).status(), pkg::STATUS_BAD_REQUEST);
    Put(base + "/zygisk.rules", current.raw());
    const std::string isolated = base + "/isolated/0/com.example.app";
    fs::create_directories(isolated + "/nested");
    Put(isolated + "/hello world.txt", "preview contents");
    Put(base + "/secret.txt", "outside scope");
    symlink((base + "/secret.txt").c_str(), (isolated + "/link").c_str());
    symlink(base.c_str(), (isolated + "/escape").c_str());
    pkg::ManagerFileRequest files;
    files.set_package_name("com.example.app");
    response = Call(dispatcher, pkg::MSG_MANAGER_FILES, &files);
    EXPECT_EQ(response.status(), pkg::STATUS_OK);
    pkg::ManagerFiles listing;
    EXPECT_TRUE(listing.ParseFromString(response.payload()));
    EXPECT_EQ(listing.entries_size(), 4);
    bool saw_link = false;
    for (const auto& entry : listing.entries()) if (entry.name() == "link") saw_link = entry.symlink();
    EXPECT_TRUE(saw_link);
    files.set_preview(true);
    files.set_relative_path("hello world.txt");
    response = Call(dispatcher, pkg::MSG_MANAGER_FILES, &files);
    EXPECT_EQ(response.status(), pkg::STATUS_OK);
    EXPECT_TRUE(listing.ParseFromString(response.payload()));
    EXPECT_EQ_STR(listing.preview(), "preview contents");
    for (const auto& bad : {"../secret.txt", "/etc/passwd", "link", "escape/secret.txt", "nested/../hello world.txt"}) {
        files.set_relative_path(bad);
        EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_FILES, &files).status(), pkg::STATUS_BAD_REQUEST);
    }
    mkfifo((isolated + "/pipe").c_str(), 0600);
    files.set_relative_path("pipe");
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_FILES, &files).status(), pkg::STATUS_BAD_REQUEST);
    Put(isolated + "/large.txt", std::string(100000, 'x'));
    files.set_relative_path("large.txt");
    response = Call(dispatcher, pkg::MSG_MANAGER_FILES, &files);
    EXPECT_TRUE(listing.ParseFromString(response.payload()));
    EXPECT_EQ(listing.preview().size(), 65536u);
    EXPECT_TRUE(listing.truncated());
    EXPECT_TRUE(listing.has_preview_size()); EXPECT_EQ(listing.preview_size(), 100000u);
    Put(isolated + "/large.txt", std::string(65536, 'a') + std::string(34464, 'b'));
    files.set_preview_offset(65536); files.set_preview_length(16384);
    response = Call(dispatcher, pkg::MSG_MANAGER_FILES, &files);
    EXPECT_EQ(response.status(), pkg::STATUS_OK);
    EXPECT_TRUE(listing.ParseFromString(response.payload()));
    EXPECT_EQ_STR(listing.preview(), std::string(16384, 'b')); EXPECT_TRUE(listing.truncated());
    files.set_preview_offset(100000);
    response = Call(dispatcher, pkg::MSG_MANAGER_FILES, &files);
    EXPECT_TRUE(listing.ParseFromString(response.payload())); EXPECT_TRUE(listing.preview().empty()); EXPECT_FALSE(listing.truncated());
    files.set_preview_offset(UINT64_MAX);
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_FILES, &files).status(), pkg::STATUS_BAD_REQUEST);
    files.set_preview_offset(0); files.set_preview_length(65537);
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_FILES, &files).status(), pkg::STATUS_BAD_REQUEST);
    files.clear_preview_offset(); files.clear_preview_length();
    files.set_preview(false);
    files.clear_relative_path();
    for (int i = 0; i < 130; ++i) Put(isolated + "/page" + std::to_string(i), "");
    response = Call(dispatcher, pkg::MSG_MANAGER_FILES, &files);
    EXPECT_TRUE(listing.ParseFromString(response.payload()));
    EXPECT_EQ(listing.entries_size(), 128);
    EXPECT_TRUE(listing.has_more());
    files.set_offset(128);
    response = Call(dispatcher, pkg::MSG_MANAGER_FILES, &files);
    EXPECT_TRUE(listing.ParseFromString(response.payload()));
    EXPECT_TRUE(listing.entries_size() > 0);
    EXPECT_FALSE(listing.has_more());
    files.set_offset(16385);
    EXPECT_EQ(Call(dispatcher, pkg::MSG_MANAGER_FILES, &files).status(), pkg::STATUS_BAD_REQUEST);
    response = Call(dispatcher, pkg::MSG_MANAGER_RUNTIME);
    EXPECT_EQ(response.status(), pkg::STATUS_OK);
    pkg::ManagerRuntime runtime;
    EXPECT_TRUE(runtime.ParseFromString(response.payload()));
    EXPECT_TRUE(runtime.processes_size() <= 512);
    EXPECT_TRUE(runtime.has_successful_isolations()); EXPECT_EQ(runtime.successful_isolations(), 0u);
    EXPECT_TRUE(yg::posix::RecordSuccessfulIsolation(base));
    response = Call(dispatcher, pkg::MSG_MANAGER_RUNTIME);
    EXPECT_TRUE(runtime.ParseFromString(response.payload())); EXPECT_EQ(runtime.successful_isolations(), 1u);
    response = Call(dispatcher, pkg::MSG_MANAGER_RULES);
    EXPECT_TRUE(current.ParseFromString(response.payload()));
    pkg::ManagerSaveRules quoted;
    quoted.set_expected_raw(current.raw());
    *quoted.add_rules() = current.rules(0);
    quoted.mutable_rules(0)->mutable_policy()->add_whitelist_dirs("My Documents");
    response = Call(dispatcher, pkg::MSG_MANAGER_SAVE_RULES, &quoted);
    EXPECT_EQ(response.status(), pkg::STATUS_OK);
    EXPECT_TRUE(current.ParseFromString(response.payload()));
    EXPECT_EQ_STR(current.rules(0).policy().whitelist_dirs(1), "My Documents");
    EXPECT_TRUE(current.raw().find("\"My Documents\"") != std::string::npos);
    fs::remove_all(base);
    printf("%d checks, %d failures\n", yg::tests::check_count(), yg::tests::failure_count());
    return yg::tests::failure_count() ? 1 : 0;
}
