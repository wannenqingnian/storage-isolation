// SPDX-License-Identifier: Apache-2.0
#include "core/transaction.h"
#include "posix/mount_service.h"
#include "test_harness.h"
#include <filesystem>
#include <fstream>
#include <unistd.h>
#include <sys/stat.h>

namespace pkg = yg::storage_isolation::v1;
namespace fs = std::filesystem;

// A worker fixture that claims success without mounting, then fails removal.
// This drives the daemon's post-commit verification and failed rollback branch.
int main(int argc, char** argv) {
    if (argc == 5 && std::string(argv[1]) == "--request") {
        pkg::WorkerRequest request;
        std::ifstream input(argv[2], std::ios::binary);
        const std::string bytes(std::istreambuf_iterator<char>(input), {});
        if (!request.ParseFromString(bytes)) return 2;
        pkg::WorkerResult result;
        if (request.mode() == pkg::WorkerRequest::MODE_APPLY) {
            result.set_ok(true); result.set_state(pkg::TRANSACTION_COMMITTED);
            for (const auto& entry : request.entries()) *result.add_applied_mounts() = entry;
        } else {
            result.set_ok(false); result.set_state(pkg::TRANSACTION_ROLLBACK_REQUIRED);
            result.set_error("injected rollback refusal");
        }
        std::ofstream output(argv[4], std::ios::binary);
        output << result.SerializeAsString();
        return 0;
    }
    char pattern[] = "/data/local/tmp/yg-audit-failure-XXXXXX";
    char* dir = mkdtemp(pattern);
    if (!dir) return 2;
    const std::string root = dir;
    {
        yg::core::TransactionManager manager(root);
        auto tx = manager.Begin("com.yg.audit", getpid());
        tx.SetState(pkg::TRANSACTION_APPLYING);
        tx.SetState(pkg::TRANSACTION_ROLLBACK_REQUIRED);
        EXPECT_TRUE(manager.Save(tx));
        yg::core::TransactionManager restarted(root);
        std::vector<yg::core::Transaction> pending;
        EXPECT_TRUE(restarted.PendingTransactions(pending));
        EXPECT_EQ(pending.size(), 1u);
        EXPECT_EQ(pending.front().state(), pkg::TRANSACTION_ROLLBACK_REQUIRED);
        EXPECT_TRUE(restarted.PendingTransactions(pending));
        EXPECT_EQ(pending.size(), 1u);
        EXPECT_FALSE(manager.Save(yg::core::Transaction("../escape")));
        EXPECT_FALSE(manager.Finish("../escape"));
        const auto outside = root + "/outside";
        std::ofstream(outside) << "unchanged";
        symlink(outside.c_str(), (root + "/bad.tx").c_str());
        EXPECT_FALSE(restarted.PendingTransactions(pending));
        EXPECT_EQ(pending.size(), 1u);
        unlink((root + "/bad.tx").c_str());
        EXPECT_TRUE(restarted.Finish(tx.id()));
        EXPECT_TRUE(restarted.PendingTransactions(pending));
        EXPECT_TRUE(pending.empty());
        yg::core::TransactionManager unavailable(root + "/missing");
        EXPECT_FALSE(unavailable.Save(tx));
    }
    {
        yg::posix::MountServiceConfig config;
        config.data_root = root + "/service";
        config.worker_path = argv[0];
        yg::posix::MountService service(config);
        pkg::ApplyIsolationRequest request;
        request.set_target_pid(getpid());
        request.mutable_policy()->set_package_name("com.yg.auditfailure");
        request.mutable_policy()->add_whitelist_dirs("Download");
        const auto result = service.Apply(request);
        std::printf("failed_rollback_state=%d error=%s\n", result.state(), result.error().c_str());
        EXPECT_EQ(result.state(), pkg::TRANSACTION_ROLLBACK_REQUIRED);
        EXPECT_TRUE(result.error().find("injected rollback refusal") != std::string::npos);
        EXPECT_TRUE(service.pending_transaction_count() >= 1);
        EXPECT_TRUE(fs::exists(config.data_root + "/transactions/" + result.transaction_id() + ".tx"));
        pkg::RemoveIsolationRequest remove;
        remove.set_target_pid(getpid()); remove.set_package_name("com.yg.auditfailure");
        const auto removed = service.Remove(remove);
        EXPECT_EQ(removed.state(), pkg::TRANSACTION_ROLLBACK_REQUIRED);
        EXPECT_TRUE(service.pending_transaction_count() >= 1);
    }
    fs::remove_all(root);
    std::printf("%d checks, %d failures\n", yg::tests::check_count(), yg::tests::failure_count());
    return yg::tests::failure_count() ? 1 : 0;
}
