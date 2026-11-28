// SPDX-License-Identifier: Apache-2.0
#include "core/rule_reload.h"
#include "test_harness.h"

#include <algorithm>

namespace yg {
namespace tests {

int RunRuleReloadTests() {
    using core::RuleSignatures;
    using Package = std::pair<int, std::string>;
    const Package first{10123, "com.example.first"};
    const Package shared{10123, "com.example.shared"};
    const Package other{10456, "com.example.other"};

    RuleSignatures previous{
        {first, {false, "old"}},
        {shared, {false, "same"}},
        {other, {false, "same"}},
    };
    RuleSignatures next = previous;
    next[first].second = "new";
    const auto changed = core::ChangedRulePackages(previous, next);
    EXPECT_EQ(changed.size(), static_cast<size_t>(2));
    EXPECT_TRUE(changed[0] == first);
    EXPECT_TRUE(changed[1] == shared);
    EXPECT_TRUE(std::find(changed.begin(), changed.end(), other) == changed.end());

    next.erase(shared);
    const auto removed = core::ChangedRulePackages(previous, next);
    EXPECT_EQ(removed.size(), static_cast<size_t>(2));
    EXPECT_TRUE(std::find(removed.begin(), removed.end(), first) != removed.end());
    EXPECT_TRUE(std::find(removed.begin(), removed.end(), shared) != removed.end());
    EXPECT_TRUE(std::find(removed.begin(), removed.end(), other) == removed.end());

    EXPECT_TRUE(core::ChangedRulePackages(previous, previous).empty());
    RuleSignatures renamed{
        {first, previous[first]},
        {shared, {false, "renamed"}},
        {other, previous[other]},
    };
    const auto renamed_changed = core::ChangedRulePackages(previous, renamed);
    EXPECT_EQ(renamed_changed.size(), static_cast<size_t>(2));
    return 0;
}

}  // namespace tests
}  // namespace yg
