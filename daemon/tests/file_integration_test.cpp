// SPDX-License-Identifier: Apache-2.0
#include "posix/file_service.h"
#include "posix/paths.h"
#include "core/policy.h"
#include "test_harness.h"
#include <filesystem>
#include <fstream>
#include <thread>
#include <chrono>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
namespace fs = std::filesystem;
namespace pkg = yg::storage_isolation::v1;
namespace {
void Put(const std::string& name, const std::string& data) { std::ofstream file(name, std::ios::binary); file.write(data.data(), data.size()); }
std::string Get(const std::string& name) { std::ifstream file(name, std::ios::binary); return std::string(std::istreambuf_iterator<char>(file), {}); }
pkg::ManagerFileRequest Scope(const std::string& relative) {
    pkg::ManagerFileRequest scope; scope.set_package_name("com.example.app"); scope.set_relative_path(relative); return scope;
}
pkg::ManagerFilePlan Call(yg::core::Dispatcher& dispatcher, pkg::MsgType type, const pkg::ManagerFileMutation& mutation) {
    pkg::Envelope request; request.set_type(type); request.set_payload(mutation.SerializeAsString());
    const auto response = dispatcher.Dispatch(request);
    EXPECT_EQ(response.status(), pkg::STATUS_OK);
    pkg::ManagerFilePlan result; EXPECT_TRUE(result.ParseFromString(response.payload())); return result;
}
pkg::ManagerFilePlan Finish(yg::core::Dispatcher& dispatcher, pkg::ManagerFileMutation mutation, const pkg::ManagerFilePlan& preview) {
    mutation.set_preview_token(preview.preview_token());
    auto result = Call(dispatcher, pkg::MSG_MANAGER_FILE_COMMIT, mutation);
    pkg::ManagerFileMutation query; query.set_preview_token(preview.preview_token());
    for (int i = 0; i < 400 && result.running(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        result = Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, query);
    }
    EXPECT_FALSE(result.running());
    return result;
}
}
int main(int argc, char** argv) {
    int public_user = 0;
    if (argc > 1) {
        const std::string id = argv[1];
        if (id.empty() || id.size() > 5 || id.find_first_not_of("0123456789") != std::string::npos) return 2;
        public_user = std::stoi(id);
        if (public_user > 21474) return 2;
    }
    std::string user, suffix;
    EXPECT_TRUE(yg::posix::SplitEmulatedPath("/storage/emulated/12/Download/a", user, suffix));
    EXPECT_EQ(user, "12"); EXPECT_EQ(suffix, "/Download/a");
    EXPECT_TRUE(yg::posix::SplitEmulatedPath("/mnt/user/12/emulated/12/Download/a", user, suffix));
    EXPECT_EQ(user, "12"); EXPECT_EQ(suffix, "/Download/a");
    EXPECT_FALSE(yg::posix::SplitEmulatedPath("/mnt/user/12/emulated/0/Download/a", user, suffix));
    EXPECT_FALSE(yg::posix::SplitEmulatedPath("/mnt/user/12/emulated/123/Download/a", user, suffix));
    EXPECT_FALSE(yg::posix::SplitEmulatedPath("/storage/emulated/21475/a", user, suffix));
    EXPECT_FALSE(yg::posix::SplitEmulatedPath("/storage/emulated/00/a", user, suffix));
    EXPECT_FALSE(yg::posix::SplitEmulatedPath("/data/media/12/a", user, suffix));
    char pattern[] = "/data/local/tmp/file-service-test-XXXXXX";
    char* created = mkdtemp(pattern);
    EXPECT_TRUE(created != nullptr);
    if (!created) return 1;
    const std::string base = created, root = base + "/isolated/0/com.example.app";
    fs::create_directories(root + "/source/nested");
    Put(root + "/source/nested/binary", std::string("a\0b", 3));
    {
        yg::core::Dispatcher dispatcher;
        yg::posix::RegisterFileHandlers(dispatcher, base);
        pkg::ManagerFileMutation mutation;
        mutation.set_action(pkg::MANAGER_FILE_ACTION_COPY); *mutation.mutable_source() = Scope("source"); *mutation.mutable_target() = Scope("copied");
        auto preview = Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation);
        EXPECT_TRUE(preview.ok()); EXPECT_EQ(preview.bytes(), 3u); EXPECT_EQ(preview.file_count(), 1u);
        EXPECT_FALSE(fs::exists(root + "/copied"));
        auto result = Finish(dispatcher, mutation, preview);
        EXPECT_TRUE(result.committed()); EXPECT_TRUE(result.ok());
        EXPECT_EQ(Get(root + "/copied/nested/binary"), std::string("a\0b", 3));
        mutation.set_preview_token(preview.preview_token());
        EXPECT_FALSE(Call(dispatcher, pkg::MSG_MANAGER_FILE_COMMIT, mutation).ok());
        mutation.clear_preview_token();
        EXPECT_FALSE(Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation).ok());
        mutation.mutable_target()->set_relative_path("changed-copy");
        preview = Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation);
        EXPECT_TRUE(preview.ok());
        Put(root + "/source/changed", "new data");
        result = Finish(dispatcher, mutation, preview);
        EXPECT_FALSE(result.committed()); EXPECT_FALSE(fs::exists(root + "/changed-copy"));
        EXPECT_TRUE(fs::exists(root + "/source/changed"));
        mutation.set_action(pkg::MANAGER_FILE_ACTION_MOVE);
        mutation.mutable_source()->set_relative_path("copied"); mutation.mutable_target()->set_relative_path("moved");
        preview = Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation);
        const int writer = open((root + "/copied/nested/binary").c_str(), O_WRONLY | O_APPEND);
        struct stat old_inode{}; EXPECT_TRUE(writer >= 0 && fstat(writer, &old_inode) == 0);
        result = Finish(dispatcher, mutation, preview);
        struct stat new_inode{}; EXPECT_TRUE(stat((root + "/moved/nested/binary").c_str(), &new_inode) == 0);
        EXPECT_EQ(old_inode.st_ino, new_inode.st_ino);
        EXPECT_TRUE(write(writer, "x", 1) == 1); close(writer);
        EXPECT_EQ(Get(root + "/moved/nested/binary"), std::string("a\0bx", 4));
        EXPECT_TRUE(result.ok()); EXPECT_FALSE(fs::exists(root + "/copied"));
        EXPECT_EQ(Get(root + "/moved/nested/binary"), std::string("a\0bx", 4));
        mutation.set_action(pkg::MANAGER_FILE_ACTION_DELETE); mutation.mutable_source()->set_relative_path("moved"); mutation.clear_target();
        preview = Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation);
        EXPECT_TRUE(fs::exists(root + "/moved"));
        result = Finish(dispatcher, mutation, preview);
        EXPECT_TRUE(result.ok()); EXPECT_FALSE(fs::exists(root + "/moved"));
        mutation.mutable_source()->clear_relative_path();
        EXPECT_FALSE(Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation).ok());
        mutation.mutable_source()->set_relative_path("../escape");
        EXPECT_FALSE(Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation).ok());
        symlink("/data/local/tmp", (root + "/source/link").c_str());
        mutation.mutable_source()->set_relative_path("source");
        EXPECT_FALSE(Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation).ok());
        unlink((root + "/source/link").c_str());
        mkfifo((root + "/pipe").c_str(), 0600);
        mutation.mutable_source()->set_relative_path("pipe");
        EXPECT_FALSE(Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation).ok());
        mutation.set_action(pkg::MANAGER_FILE_ACTION_MKDIR); mutation.clear_source(); *mutation.mutable_target() = Scope("new-directory");
        preview = Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation);
        result = Finish(dispatcher, mutation, preview);
        EXPECT_TRUE(result.ok()); EXPECT_TRUE(fs::is_directory(root + "/new-directory"));
        pkg::ManagerFileRequest space = Scope("source");
        pkg::Envelope request; request.set_type(pkg::MSG_MANAGER_SPACE); request.set_payload(space.SerializeAsString());
        auto reply = dispatcher.Dispatch(request); pkg::ManagerSpace usage;
        EXPECT_EQ(reply.status(), pkg::STATUS_OK); EXPECT_TRUE(usage.ParseFromString(reply.payload()));
        EXPECT_EQ(usage.bytes(), 11u); EXPECT_EQ(usage.files(), 2u); EXPECT_EQ(usage.children_size(), 2);
        EXPECT_FALSE(usage.truncated());
        const auto public_relative = "Download/yg-full-test-" + std::to_string(getpid());
        pkg::ManagerFileRequest public_scope;
        public_scope.set_shared_storage(true); public_scope.set_user_id(public_user);
        std::string public_root, public_path, public_error;
        EXPECT_TRUE(yg::posix::ResolveManagerFile(base, public_scope, true, public_root, public_path, public_error));
        const auto public_dir = public_root + "/" + public_relative;
        const bool fresh = fs::create_directory(public_dir);
        EXPECT_TRUE(fresh);
        if (fresh) {
            mutation.set_action(pkg::MANAGER_FILE_ACTION_MOVE);
            *mutation.mutable_source() = Scope("source/nested/binary");
            mutation.mutable_target()->Clear(); mutation.mutable_target()->set_shared_storage(true);
            mutation.mutable_target()->set_user_id(public_user);
            mutation.mutable_target()->set_relative_path(public_relative + "/result.bin");
            preview = Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation);
            EXPECT_TRUE(preview.ok());
            result = Finish(dispatcher, mutation, preview);
            EXPECT_FALSE(result.committed());
            EXPECT_TRUE(fs::exists(root + "/source/nested/binary"));
            EXPECT_FALSE(fs::exists(public_dir + "/result.bin"));
            mutation.set_action(pkg::MANAGER_FILE_ACTION_COPY); mutation.clear_preview_token();
            preview = Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation);
            result = Finish(dispatcher, mutation, preview);
            EXPECT_TRUE(result.committed());
            EXPECT_EQ(Get(public_dir + "/result.bin"), std::string("a\0b", 3));
            EXPECT_TRUE(fs::exists(root + "/source/nested/binary"));
            auto overwrite = mutation;
            *overwrite.mutable_source() = Scope("source/changed");
            EXPECT_FALSE(Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, overwrite).ok());
            EXPECT_EQ(Get(public_dir + "/result.bin"), std::string("a\0b", 3));
            mutation.mutable_source()->CopyFrom(mutation.target());
            *mutation.mutable_target() = Scope("returned.bin");
            preview = Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation);
            result = Finish(dispatcher, mutation, preview);
            EXPECT_TRUE(result.committed()); EXPECT_EQ(Get(root + "/returned.bin"), std::string("a\0b", 3));
            if (!result.error().empty()) printf("public source cleanup: %s\n", result.error().c_str());
            // Android FUSE retains cached stat data after a backing rename; opening and
            // enumerating the original name must prove that its data is no longer there.
            const int removed = open((public_dir + "/result.bin").c_str(), O_RDONLY);
            EXPECT_TRUE(removed >= 0); if (removed >= 0) close(removed);
            bool listed = false;
            for (const auto& item : fs::directory_iterator(public_dir)) if (item.path().filename() == "result.bin") listed = true;
            EXPECT_TRUE(listed); EXPECT_TRUE(fs::exists("/data/media/" + std::to_string(public_user) + "/" + public_relative + "/result.bin"));
            fs::create_directory(public_dir + "/folder"); Put(public_dir + "/folder/file", "public delete");
            mutation.set_action(pkg::MANAGER_FILE_ACTION_DELETE); mutation.mutable_source()->set_relative_path(public_relative + "/folder"); mutation.clear_target();
            preview = Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation);
            result = Finish(dispatcher, mutation, preview);
            EXPECT_TRUE(result.committed()); EXPECT_FALSE(fs::exists(public_dir + "/folder"));
            fs::remove_all(public_dir);
        }
        // Fixed app scopes are resolved from policy; read-only sharing cannot be a write target.
        pkg::IsolationPolicy policy; policy.set_package_name("com.example.app");
        auto* share = policy.add_shared_folders(); share->set_owner_package("com.owner.app");
        share->set_source_dir("pictures"); share->set_target_dir("shared"); share->set_read_only(true);
        Put(base + "/zygisk.rules", "10001 com.example.app\n#yg-policy " + yg::core::EncodeExtendedPolicy(policy) + "\n");
        chmod((base + "/zygisk.rules").c_str(), 0600);
        std::string resolved_root, relative, error;
        EXPECT_TRUE(yg::posix::ResolveManagerFile(base, Scope("shared/picture"), false, resolved_root, relative, error));
        EXPECT_EQ(relative, "pictures/picture"); EXPECT_EQ(resolved_root, base + "/isolated/0/com.owner.app");
        EXPECT_FALSE(yg::posix::ResolveManagerFile(base, Scope("shared/picture"), true, resolved_root, relative, error));
        const int large = open((root + "/large").c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
        EXPECT_TRUE(large >= 0);
        if (large >= 0) { EXPECT_EQ(ftruncate(large, 256 * 1024 * 1024), 0); close(large); }
        mutation.Clear(); mutation.set_action(pkg::MANAGER_FILE_ACTION_COPY); *mutation.mutable_source() = Scope("large"); *mutation.mutable_target() = Scope("cancelled");
        preview = Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation);
        mutation.set_preview_token(preview.preview_token());
        result = Call(dispatcher, pkg::MSG_MANAGER_FILE_COMMIT, mutation);
        result = Call(dispatcher, pkg::MSG_MANAGER_FILE_CANCEL, mutation);
        for (int i = 0; i < 400 && result.running(); ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); result = Call(dispatcher, pkg::MSG_MANAGER_FILE_PLAN, mutation); }
        EXPECT_FALSE(result.running()); EXPECT_FALSE(result.committed()); EXPECT_FALSE(fs::exists(root + "/cancelled")); EXPECT_TRUE(fs::exists(root + "/large"));
    }
    // A service crash after quarantining the source must not strand or overwrite user data.
    const std::string recovery_token(32, 'a');
    Put(root + "/recover-me", "original source");
    struct stat source{}; stat((root + "/recover-me").c_str(), &source);
    pkg::ManagerFileJournal journal;
    journal.mutable_plan()->set_source_path(root + "/recover-me"); journal.mutable_plan()->set_target_path(root + "/target"); journal.mutable_plan()->set_preview_token(recovery_token);
    journal.set_source_device(source.st_dev); journal.set_source_inode(source.st_ino);
    Put(base + "/file-jobs/" + recovery_token, journal.SerializeAsString()); chmod((base + "/file-jobs/" + recovery_token).c_str(), 0600);
    fs::rename(root + "/recover-me", root + "/.yg-trash-" + recovery_token);
    {
        yg::core::Dispatcher dispatcher; yg::posix::RegisterFileHandlers(dispatcher, base);
        EXPECT_EQ(Get(root + "/recover-me"), "original source"); EXPECT_FALSE(fs::exists(root + "/.yg-trash-" + recovery_token));
        pkg::Envelope request; request.set_type(pkg::MSG_MANAGER_FILE_TASKS);
        const auto response = dispatcher.Dispatch(request); pkg::ManagerFileTasks tasks;
        EXPECT_TRUE(tasks.ParseFromString(response.payload())); EXPECT_EQ(tasks.recovery_messages_size(), 1);
    }
    // A newly created original name always wins over recovery of an older source.
    Put(base + "/file-jobs/" + recovery_token, journal.SerializeAsString()); chmod((base + "/file-jobs/" + recovery_token).c_str(), 0600);
    fs::rename(root + "/recover-me", root + "/.yg-trash-" + recovery_token); Put(root + "/recover-me", "new source");
    {
        yg::core::Dispatcher dispatcher; yg::posix::RegisterFileHandlers(dispatcher, base);
        EXPECT_EQ(Get(root + "/recover-me"), "new source"); EXPECT_EQ(Get(root + "/.yg-trash-" + recovery_token), "original source");
    }
    fs::remove_all(base);
    printf("%d checks, %d failures\n", yg::tests::check_count(), yg::tests::failure_count());
    return yg::tests::failure_count() ? 1 : 0;
}
