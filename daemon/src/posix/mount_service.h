// SPDX-License-Identifier: Apache-2.0
//
// Orchestrates one isolation transaction end to end:
//
//   validate policy -> resolve process identity -> prepare isolation
//   directory -> build plan -> persist journal -> spawn mount worker ->
//   collect result -> update journal state
//
// The daemon itself never calls setns: the mount worker is the only process
// that enters a foreign mount namespace.
#ifndef YG_POSIX_MOUNT_SERVICE_H
#define YG_POSIX_MOUNT_SERVICE_H

#include <string>
#include <vector>

#include "core/mount_planner.h"
#include "core/procfs.h"
#include "core/transaction.h"
#include "posix/paths.h"
#include "proto/isolation.pb.h"

namespace yg {
namespace posix {

struct MountServiceConfig {
    std::string data_root = kDefaultDataRoot;
    std::string worker_path = kDefaultWorkerPath;
    // Timeout for one worker run.
    int worker_timeout_seconds = 10;
};

class MountService {
public:
    explicit MountService(MountServiceConfig config);

    // Applies an isolation policy to a running process.
    //
    // Returns a TransactionResult for the protocol; on success the state is
    // TRANSACTION_COMMITTED.
    yg::storage_isolation::v1::TransactionResult Apply(
        const yg::storage_isolation::v1::ApplyIsolationRequest& request,
        const core::procfs::ProcessIdentity* expected = nullptr);

    // Removes the isolation of a process by rolling back the recorded
    // journal entries.
    yg::storage_isolation::v1::TransactionResult Remove(
        const yg::storage_isolation::v1::RemoveIsolationRequest& request);

    // Reattaches only the missing storage entry covers without replaying
    // already-present mounts or incrementing the user-visible success count.
    yg::storage_isolation::v1::TransactionResult RestoreStorageCovers(
        const yg::storage_isolation::v1::IsolationPolicy& policy,
        int32_t target_pid, const std::vector<std::string>& targets,
        const core::procfs::ProcessIdentity* expected);

    // Number of transactions currently journaled.
    size_t pending_transaction_count();

    // True when the data root layout is usable (directories exist).
    bool EnsureLayout(std::string& out_error);

private:
    struct WorkerRun {
        bool exited = false;
        int exit_code = -1;
        std::string error;
        yg::storage_isolation::v1::WorkerResult result;
        bool RolledBack() const {
            return exited && exit_code == 0 && result.ok() &&
                result.state() == yg::storage_isolation::v1::TRANSACTION_ROLLED_BACK;
        }
    };

    bool PrepareIsolationDirectory(
        const yg::storage_isolation::v1::IsolationPolicy& policy,
        const yg::core::procfs::ProcessIdentity& identity, std::string& out_error,
        const std::vector<std::string>& expanded_dirs = {});

    bool DetectLayout(int32_t user_id, int32_t target_pid, const std::string& mountinfo_content,
                      yg::core::StorageLayout& out_layout, std::string& out_error);

    WorkerRun RunWorker(const yg::storage_isolation::v1::WorkerRequest& request,
                        const core::Transaction& transaction);

    MountServiceConfig config_;
    core::TransactionManager transactions_;
};

}  // namespace posix
}  // namespace yg

#endif  // YG_POSIX_MOUNT_SERVICE_H
