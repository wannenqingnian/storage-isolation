// SPDX-License-Identifier: Apache-2.0
#ifndef YG_POSIX_MONITOR_SERVICE_H
#define YG_POSIX_MONITOR_SERVICE_H
#include <atomic>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include "core/monitor.h"

namespace yg {
namespace posix {
class MonitorService {
public:
    explicit MonitorService(std::string data_root = {});
    ~MonitorService();
    storage_isolation::v1::MonitorControlReply Start(storage_isolation::v1::MonitorConfig config);
    storage_isolation::v1::MonitorControlReply Stop();
    storage_isolation::v1::MonitorControlReply Status();
    storage_isolation::v1::MonitorReadReply Read(const storage_isolation::v1::MonitorReadRequest& request);
    storage_isolation::v1::MonitorReadReply Query(const storage_isolation::v1::MonitorReadRequest& request);
    storage_isolation::v1::MonitorControlReply Clear();
private:
    struct RecentMonitorEvent {
        int32_t uid = 0;
        int64_t timestamp_ms = 0;
        std::string op_group;
        std::string path;
        std::string target;
    };

    bool SaveHistoryLocked();
    void SetFuseMonitorFlag(bool enabled);
    void ReadFuseOperations(bool enabled = true);
    void ReadAppOperations(bool enabled = true);
    std::string ResolvePackageForUid(int32_t uid);
    bool IsDuplicateRecentEvent(int32_t uid, int64_t timestamp_ms,
                                const std::string& operation,
                                const std::string& path,
                                const std::string& target,
                                bool record_entry);
    bool IsRecentPathEvent(int64_t timestamp_ms,
                           const std::string& op_group,
                           const std::string& path);
    void Run();
    bool AddTree(const std::string& path, unsigned depth);
    bool AddBackingTree(const std::string& path, unsigned depth);
    void RemoveTree(const std::string& path);
    bool SetupFanotify(std::string& error);
    void ReadInotify();
    void ReadBackingInotify();
    void ReadFanotify();
    void Record(const std::string& path, storage_isolation::v1::MonitorKind kind,
                storage_isolation::v1::MonitorBackend backend, bool directory,
                uint32_t cookie = 0, int32_t pid = 0);
    void Publish();

    storage_isolation::v1::MonitorConfig config_;
    storage_isolation::v1::MonitorMetrics metrics_, snapshot_;
    core::MonitorHistory history_;
    std::unordered_map<int, std::string> watches_;
    std::mutex mutex_;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    int notify_fd_ = -1;
    int fan_fd_ = -1;
    int wake_fd_ = -1;
    std::string data_root_;
    bool history_dirty_ = false;
    bool kernel_watch_ = false;
    bool backing_watch_ = false;
    int64_t session_start_ms_ = 0;
    int64_t last_overflow_ms_ = 0;
    std::deque<RecentMonitorEvent> recent_fuse_events_;
    std::unordered_map<int32_t, std::string> uid_package_cache_;
    int64_t uid_cache_loaded_ms_ = 0;
};
}  // namespace posix
}  // namespace yg
#endif
