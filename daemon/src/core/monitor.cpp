// SPDX-License-Identifier: Apache-2.0
#include "core/monitor.h"
#include "core/export_rules.h"
#include <algorithm>
#include <cctype>

namespace yg {
namespace core {
namespace pkg = storage_isolation::v1;

bool MonitorContains(const std::string& root, const std::string& path) {
    return root == path || (path.size() > root.size() &&
        path.compare(0, root.size(), root) == 0 && path[root.size()] == '/');
}

bool IsAppPrivateRelativePath(const std::string& relative,
                              const std::string& package_name) {
    for (const char* dir : {"Android/data", "Android/obb", "Android/sandbox"}) {
        if (MonitorContains(dir, relative)) return true;
    }
    if (!package_name.empty() &&
        MonitorContains("Android/media/" + package_name, relative)) {
        return true;
    }
    return false;
}

bool IsSharedStorageAppPrivatePath(const std::string& path,
                                   const std::string& package_name) {
    static constexpr const char kPrefix[] = "/storage/emulated/";
    static constexpr size_t kPrefixLen = sizeof(kPrefix) - 1;
    if (path.rfind(kPrefix, 0) != 0) return false;
    const size_t slash = path.find('/', kPrefixLen);
    if (slash == std::string::npos || slash == kPrefixLen) return false;
    for (size_t i = kPrefixLen; i < slash; ++i) {
        if (path[i] < '0' || path[i] > '9') return false;
    }
    return IsAppPrivateRelativePath(path.substr(slash + 1), package_name);
}

bool IsSharedStorageSubtree(const std::string& path) {
    return path == "/storage/emulated" || path.rfind("/storage/emulated/", 0) == 0;
}

bool ShouldUseAppOnlyMonitor(const std::string& data_root,
                             const pkg::MonitorConfig& config) {
    if (data_root != "/data/adb/storage-isolation" ||
        config.backend() != pkg::MONITOR_BACKEND_AUTO ||
        config.roots_size() == 0) {
        return false;
    }
    for (const auto& root : config.roots()) {
        if (!IsSharedStorageSubtree(root)) return false;
    }
    return true;
}

std::string ValidateMonitorConfig(const pkg::MonitorConfig& config) {
    if (config.roots_size() == 0 || config.roots_size() > 32) return "expected 1..32 monitor roots";
    if (!pkg::MonitorBackend_IsValid(config.backend())) return "invalid monitor backend";
    if (!pkg::MonitorRetention_IsValid(config.retention())) return "invalid monitor retention";
    if (config.max_events() > 4096 || config.max_watches() > 4096) return "monitor resource limit exceeded";
    for (int i = 0; i < config.roots_size(); ++i) {
        const auto& root = config.roots(i);
        if (!IsExportPath(root, true)) return "monitor roots must be normalized absolute paths";
        for (int j = 0; j < i; ++j) {
            if (ExportPathsOverlap(root, config.roots(j))) return "overlapping monitor roots";
        }
    }
    return {};
}

void MonitorHistory::Reset(size_t capacity) {
    capacity_ = capacity ? capacity : 1024;
    records_.clear();
}

bool MonitorHistory::Append(pkg::MonitorRecord record) {
    record.set_sequence(++sequence_);
    const bool evicted = records_.size() >= capacity_;
    if (evicted) records_.pop_front();
    records_.push_back(std::move(record));
    return evicted;
}

void MonitorHistory::Resize(size_t capacity) {
    capacity_ = capacity ? capacity : 1024;
    while (records_.size() > capacity_) records_.pop_front();
}

size_t MonitorHistory::PruneBefore(int64_t cutoff_ms) {
    size_t removed = 0;
    while (!records_.empty() && records_.front().timestamp_ms() < cutoff_ms) {
        records_.pop_front();
        ++removed;
    }
    return removed;
}

pkg::MonitorReadReply MonitorHistory::Snapshot() const {
    pkg::MonitorReadReply out;
    out.set_next_sequence(sequence_);
    for (const auto& record : records_) *out.add_records() = record;
    return out;
}

bool MonitorHistory::Restore(const pkg::MonitorReadReply& snapshot) {
    uint64_t previous = 0;
    if (snapshot.records_size() > 4096) return false;
    for (const auto& item : snapshot.records()) {
        if (item.sequence() <= previous || item.sequence() > snapshot.next_sequence() ||
            item.path().size() > 4096 || item.target_path().size() > 4096 || item.resolved_path().size() > 4096 ||
            item.package_name().size() > 255 || item.operation().size() > 64 || item.command().size() > 256) return false;
        previous = item.sequence();
    }
    sequence_ = snapshot.next_sequence();
    records_.assign(snapshot.records().begin(), snapshot.records().end());
    Resize(capacity_);
    return true;
}

pkg::MonitorReadReply MonitorHistory::Query(const pkg::MonitorReadRequest& request) const {
    pkg::MonitorReadReply out;
    out.set_oldest_sequence(records_.empty() ? sequence_ + 1 : records_.front().sequence());
    const auto lower = [](std::string text) {
        std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return std::tolower(c); });
        return text;
    };
    const auto keyword = lower(request.path_keyword());
    const uint32_t limit = request.limit() ? std::min(request.limit(), 128u) : 100;
    for (auto it = records_.rbegin(); it != records_.rend(); ++it) {
        const auto& record = *it;
        if (request.before_sequence() && record.sequence() >= request.before_sequence()) continue;
        if (lower(record.path()).find(keyword) == std::string::npos && lower(record.target_path()).find(keyword) == std::string::npos) continue;
        const bool included = std::find(request.packages().begin(), request.packages().end(), record.package_name()) != request.packages().end();
        if ((request.package_mode() == 1 && !included) || (request.package_mode() == 2 && included)) continue;
        const bool operation = !record.operation().empty();
        if ((request.result_filter() == 1 && (!operation || !record.operation_succeeded())) ||
            (request.result_filter() == 2 && (!operation || record.operation_succeeded())) ||
            (request.result_filter() == 3 && !record.isolated()) || (request.result_filter() == 4 && operation)) continue;
        if (request.kinds_size() && std::find(request.kinds().begin(), request.kinds().end(), record.kind()) == request.kinds().end()) continue;
        bool own = false;
        if (request.exclude_own_files() && !record.package_name().empty() && record.uid() >= 0) {
            const auto base = "/storage/emulated/" + std::to_string(record.uid() / 100000) + "/Android/";
            for (const char* dir : {"data/", "media/", "obb/"}) {
                if (MonitorContains(base + dir + record.package_name(), record.path())) own = true;
            }
        }
        if (own) continue;
        if (out.records_size() == static_cast<int>(limit)) { out.set_has_more(true); break; }
        *out.add_records() = record;
        out.set_next_sequence(record.sequence());
    }
    return out;
}

pkg::MonitorReadReply MonitorHistory::Read(uint64_t after, uint32_t limit) const {
    pkg::MonitorReadReply reply;
    const bool future = after > sequence_;
    reply.set_next_sequence(future ? 0 : after);
    // sequence_ + 1 also exposes history cleared by restarting the monitor.
    const uint64_t oldest = records_.empty() ? sequence_ + 1 : records_.front().sequence();
    reply.set_oldest_sequence(oldest);
    reply.set_gap(future || (after != 0 && after < oldest - 1));
    const uint32_t count = limit == 0 ? 100 : (limit > 128 ? 128 : limit);
    for (const auto& record : records_) {
        if (!future && record.sequence() <= after) continue;
        *reply.add_records() = record;
        reply.set_next_sequence(record.sequence());
        if (reply.records_size() >= static_cast<int>(count)) break;
    }
    return reply;
}
}  // namespace core
}  // namespace yg
