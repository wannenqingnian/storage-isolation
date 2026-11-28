// SPDX-License-Identifier: Apache-2.0
#ifndef YG_ZYGISK_RULES_H
#define YG_ZYGISK_RULES_H
#include <sstream>
#include "core/policy.h"

namespace yg {
inline bool SelectZygiskRule(const std::string& contents, int uid, const std::string& name,
                             storage_isolation::v1::IsolationPolicy& policy) {
    policy.Clear();
    if (contents.size() > 65536 || uid < 0 || uid % 100000 < 10000 || uid % 100000 >= 20000 ||
        !core::ValidatePackageName(name).empty()) return false;
    std::vector<storage_isolation::v1::ManagerRule> rules;
    std::string error;
    if (!core::ParseStoredRules(contents, rules, error)) return false;
    for (const auto& rule : rules) {
        if (!rule.disabled() && rule.uid() == uid && rule.policy().package_name() == name) { policy = rule.policy(); return true; }
    }
    return false;
}
}  // namespace yg
#endif
