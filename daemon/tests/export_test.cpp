// SPDX-License-Identifier: Apache-2.0
#include "core/export_rules.h"
#include "test_harness.h"

namespace yg {
namespace tests {
int RunExportTests() {
    namespace pkg = storage_isolation::v1;
    pkg::ExportEngineConfig config;
    EXPECT_FALSE(core::ValidateExportConfig(config).empty());
    auto* rule = config.add_rules();
    rule->set_package_name("com.example.app");
    rule->set_source_dir("/data/source");
    rule->set_target_dir("/storage/target");
    EXPECT_TRUE(core::ValidateExportConfig(config).empty());
    for (const auto& path : {"/", "/a/../b", "/a/./b", "/a//b", "/a/", "relative"}) {
        rule->set_source_dir(path);
        EXPECT_FALSE(core::ValidateExportConfig(config).empty());
    }
    rule->set_source_dir(std::string("/data/a\0b", 9));
    EXPECT_FALSE(core::ValidateExportConfig(config).empty());
    rule->set_source_dir("/data/source");
    rule->set_target_dir("/data/source/out");
    EXPECT_FALSE(core::ValidateExportConfig(config).empty());
    rule->set_target_dir("/data");
    EXPECT_FALSE(core::ValidateExportConfig(config).empty());
    rule->set_target_dir("/data/source2");
    EXPECT_TRUE(core::ValidateExportConfig(config).empty());
    auto* second = config.add_rules();
    *second = config.rules(0);
    second->set_source_dir("/data/other");
    second->set_target_dir("/data/source/loop");
    EXPECT_FALSE(core::ValidateExportConfig(config).empty());
    EXPECT_FALSE(core::IsExportPath("../outside", false));
    EXPECT_TRUE(core::IsExportPath("DCIM/a b.jpg", false));
    pkg::ExportMetrics metrics;
    core::ExportQueue queue(1);
    queue.Push({0, "a", false}, metrics);
    queue.Push({0, "a", true}, metrics);
    queue.Push({0, "b", false}, metrics);
    EXPECT_EQ(queue.size(), 1u);
    EXPECT_EQ(metrics.events_coalesced(), 1u);
    EXPECT_EQ(metrics.events_dropped(), 1u);
    EXPECT_TRUE(queue.TakeOverflow());
    EXPECT_FALSE(queue.TakeOverflow());
    core::ExportEvent event;
    EXPECT_TRUE(queue.Pop(event));
    EXPECT_TRUE(event.deleted);
    EXPECT_FALSE(queue.Pop(event));
    return failure_count();
}
}  // namespace tests
}  // namespace yg
