// SPDX-License-Identifier: Apache-2.0
#include "core/export_rules.h"
#include "core/policy.h"

namespace yg {
namespace core {
namespace pkg = storage_isolation::v1;

bool IsExportPath(const std::string& path, bool absolute) {
    if (path.empty() || (path.front() == '/') != absolute || path == "/") return false;
    size_t start = absolute ? 1 : 0;
    while (start <= path.size()) {
        const size_t end = path.find('/', start);
        const std::string part = path.substr(start, end - start);
        if (part.empty() || part == "." || part == ".." || part.size() > 255) return false;
        for (unsigned char c : part) {
            if (c < 32 || c == 127 || c == '\\') return false;
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return path.size() < 4096;
}

bool ExportPathsOverlap(const std::string& a, const std::string& b) {
    return a == b || (a.size() > b.size() && a.compare(0, b.size(), b) == 0 && a[b.size()] == '/') ||
           (b.size() > a.size() && b.compare(0, a.size(), a) == 0 && b[a.size()] == '/');
}

std::string ValidateExportConfig(const pkg::ExportEngineConfig& config) {
    if (config.rules_size() == 0 || config.rules_size() > 128) return "expected 1..128 export rules";
    if (config.max_queue_events() > 65536 || config.max_watches() > 65536 ||
        config.log_max_bytes() > 64u * 1024 * 1024 || config.log_max_files() > 16) {
        return "export resource limit exceeded";
    }
    for (const auto& rule : config.rules()) {
        if (!ValidatePackageName(rule.package_name()).empty() || rule.user_id() < 0 ||
            rule.user_id() > 21474) return "invalid package or user id";
        if (!IsExportPath(rule.source_dir(), true) || !IsExportPath(rule.target_dir(), true)) {
            return "export roots must be normalized absolute paths";
        }
        if (!pkg::ExportBackend_IsValid(rule.backend())) return "invalid export backend";
        for (const auto& other : config.rules()) {
            if (ExportPathsOverlap(rule.source_dir(), other.target_dir())) return "source/target overlap";
        }
    }
    for (int i = 0; i < config.rules_size(); ++i) {
        for (int j = i + 1; j < config.rules_size(); ++j) {
            if (ExportPathsOverlap(config.rules(i).source_dir(), config.rules(j).source_dir()) ||
                ExportPathsOverlap(config.rules(i).target_dir(), config.rules(j).target_dir())) {
                return "ambiguous overlapping rules";
            }
        }
    }
    return {};
}

void ExportQueue::Push(ExportEvent event, pkg::ExportMetrics& metrics) {
    for (auto& pending : events_) {
        if (pending.rule == event.rule && pending.path == event.path) {
            pending.deleted = event.deleted;
            metrics.set_events_coalesced(metrics.events_coalesced() + 1);
            return;
        }
    }
    if (events_.size() >= limit_) {
        overflow_ = true;
        metrics.set_events_dropped(metrics.events_dropped() + 1);
        return;
    }
    events_.push_back(std::move(event));
}

bool ExportQueue::Pop(ExportEvent& event) {
    if (events_.empty()) return false;
    event = std::move(events_.front());
    events_.pop_front();
    return true;
}

bool ExportQueue::TakeOverflow() {
    const bool result = overflow_;
    overflow_ = false;
    return result;
}
}  // namespace core
}  // namespace yg
