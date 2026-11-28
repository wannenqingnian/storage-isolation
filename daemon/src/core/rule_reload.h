// SPDX-License-Identifier: Apache-2.0
#ifndef YG_CORE_RULE_RELOAD_H
#define YG_CORE_RULE_RELOAD_H

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace yg {
namespace core {

using RuleSignature = std::pair<bool, std::string>;
using RuleSignatures = std::map<std::pair<int, std::string>, RuleSignature>;

// Returns each package whose rule changed. When one package in a shared UID
// group changes, every installed rule in that UID is restarted once so the
// group's processes observe one consistent policy.
inline std::vector<std::pair<int, std::string>> ChangedRulePackages(
    const RuleSignatures& previous, const RuleSignatures& next) {
    std::set<int> changed_uids;
    for (const auto& item : next) {
        const auto before = previous.find(item.first);
        if (before == previous.end() || before->second != item.second) {
            changed_uids.insert(item.first.first);
        }
    }
    for (const auto& item : previous) {
        if (next.find(item.first) == next.end()) changed_uids.insert(item.first.first);
    }

    std::set<std::pair<int, std::string>> packages;
    for (const auto& item : previous) {
        if (changed_uids.count(item.first.first)) packages.insert(item.first);
    }
    for (const auto& item : next) {
        if (changed_uids.count(item.first.first)) packages.insert(item.first);
    }
    return {packages.begin(), packages.end()};
}

}  // namespace core
}  // namespace yg

#endif  // YG_CORE_RULE_RELOAD_H
