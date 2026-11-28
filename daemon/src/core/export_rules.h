// SPDX-License-Identifier: Apache-2.0
#ifndef YG_CORE_EXPORT_RULES_H
#define YG_CORE_EXPORT_RULES_H

#include <deque>
#include <string>
#include "proto/isolation.pb.h"

namespace yg {
namespace core {

bool IsExportPath(const std::string& path, bool absolute);
bool ExportPathsOverlap(const std::string& a, const std::string& b);
std::string ValidateExportConfig(const storage_isolation::v1::ExportEngineConfig& config);

struct ExportEvent {
    int rule = 0;
    std::string path;
    bool deleted = false;
};

class ExportQueue {
public:
    explicit ExportQueue(size_t limit) : limit_(limit) {}
    void Push(ExportEvent event, storage_isolation::v1::ExportMetrics& metrics);
    bool Pop(ExportEvent& event);
    bool TakeOverflow();
    size_t size() const { return events_.size(); }

private:
    size_t limit_;
    bool overflow_ = false;
    std::deque<ExportEvent> events_;
};

}  // namespace core
}  // namespace yg
#endif
