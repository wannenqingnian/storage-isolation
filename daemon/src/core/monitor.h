// SPDX-License-Identifier: Apache-2.0
#ifndef YG_CORE_MONITOR_H
#define YG_CORE_MONITOR_H
#include <deque>
#include "proto/isolation.pb.h"

namespace yg {
namespace core {
std::string ValidateMonitorConfig(const storage_isolation::v1::MonitorConfig& config);
bool MonitorContains(const std::string& root, const std::string& path);
bool IsAppPrivateRelativePath(const std::string& relative,
                              const std::string& package_name = std::string());
bool IsSharedStorageAppPrivatePath(const std::string& path,
                                   const std::string& package_name = std::string());
bool IsSharedStorageSubtree(const std::string& path);
bool ShouldUseAppOnlyMonitor(const std::string& data_root,
                             const storage_isolation::v1::MonitorConfig& config);

// Caller serializes access; sequences survive stop/start within one daemon.
class MonitorHistory {
public:
    void Reset(size_t capacity);
    bool Append(storage_isolation::v1::MonitorRecord record);
    storage_isolation::v1::MonitorReadReply Read(uint64_t after, uint32_t limit) const;
    storage_isolation::v1::MonitorReadReply Query(const storage_isolation::v1::MonitorReadRequest& request) const;
    storage_isolation::v1::MonitorReadReply Snapshot() const;
    bool Restore(const storage_isolation::v1::MonitorReadReply& snapshot);
    void Resize(size_t capacity);
    size_t PruneBefore(int64_t cutoff_ms);
    size_t size() const { return records_.size(); }
private:
    size_t capacity_ = 1024;
    uint64_t sequence_ = 0;
    std::deque<storage_isolation::v1::MonitorRecord> records_;
};
}  // namespace core
}  // namespace yg
#endif
