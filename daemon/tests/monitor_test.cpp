// SPDX-License-Identifier: Apache-2.0
#include "core/monitor.h"
#include "test_harness.h"
namespace yg {
namespace tests {
int RunMonitorTests() {
    namespace pkg = storage_isolation::v1;
    pkg::MonitorConfig config;
    EXPECT_FALSE(core::ValidateMonitorConfig(config).empty());
    config.add_roots("/data/source");
    EXPECT_TRUE(core::ValidateMonitorConfig(config).empty());
    config.add_roots("/data/source2");
    EXPECT_TRUE(core::ValidateMonitorConfig(config).empty());
    config.set_roots(1, "/data/source/nested");
    EXPECT_FALSE(core::ValidateMonitorConfig(config).empty());
    config.mutable_roots()->RemoveLast();
    for (const auto& bad : {"/", "relative", "/a/../b", "/a//b", "/a/", "/a/./b"}) {
        config.set_roots(0, bad);
        EXPECT_FALSE(core::ValidateMonitorConfig(config).empty());
    }
    config.set_roots(0, "/data/source");
    config.set_max_events(4097);
    EXPECT_FALSE(core::ValidateMonitorConfig(config).empty());
    config.set_max_events(1024);
    config.set_retention(pkg::MONITOR_RETENTION_ONE_WEEK);
    EXPECT_TRUE(core::ValidateMonitorConfig(config).empty());
    config.set_retention(static_cast<pkg::MonitorRetention>(99));
    EXPECT_FALSE(core::ValidateMonitorConfig(config).empty());
    EXPECT_TRUE(core::MonitorContains("/a", "/a/b"));
    EXPECT_FALSE(core::MonitorContains("/a", "/ab"));
    core::MonitorHistory history;
    history.Reset(2);
    pkg::MonitorRecord record;
    EXPECT_FALSE(history.Append(record));
    EXPECT_FALSE(history.Append(record));
    EXPECT_TRUE(history.Append(record));
    auto read = history.Read(1, 1);
    EXPECT_EQ(read.records_size(), 1);
    EXPECT_EQ(read.records(0).sequence(), 2u);
    EXPECT_FALSE(read.gap());
    history.Append(record);
    EXPECT_TRUE(history.Read(1, 100).gap());
    EXPECT_EQ(history.Read(0, 999).records_size(), 2);
    read = history.Read(3, 100);
    EXPECT_EQ(read.next_sequence(), 4u);
    history.Reset(2);
    EXPECT_TRUE(history.Read(1, 100).gap());
    history.Append(record);
    EXPECT_EQ(history.Read(0, 100).records(0).sequence(), 5u);
    EXPECT_TRUE(history.Read(999, 100).gap());
    EXPECT_EQ(history.Read(999, 100).next_sequence(), 5u);
    history.Reset(8);
    record.set_uid(10123);
    record.set_package_name("com.example.app");
    record.set_path("/storage/emulated/0/Android/data/com.example.app/private");
    record.set_operation("open"); record.set_operation_succeeded(true);
    history.Append(record);
    record.set_path("/storage/emulated/0/Download/HELLO.txt");
    record.set_operation_succeeded(false); record.set_result_errno(2);
    history.Append(record);
    pkg::MonitorReadRequest query;
    query.set_limit(1);
    auto page = history.Query(query);
    EXPECT_EQ(page.records_size(), 1);
    EXPECT_TRUE(page.has_more());
    const auto last = page.next_sequence();
    query.set_before_sequence(last);
    EXPECT_EQ(history.Query(query).records_size(), 1);
    EXPECT_FALSE(history.Query(query).has_more());
    query.clear_before_sequence(); query.set_path_keyword("hello");
    EXPECT_EQ(history.Query(query).records_size(), 1);
    query.clear_path_keyword(); query.set_exclude_own_files(true);
    EXPECT_EQ(history.Query(query).records(0).path(), record.path());
    query.set_exclude_own_files(false); query.set_result_filter(1);
    EXPECT_TRUE(history.Query(query).records(0).operation_succeeded());
    query.set_result_filter(2);
    EXPECT_EQ(history.Query(query).records(0).result_errno(), 2);
    query.set_result_filter(0); query.add_packages("com.other.app"); query.set_package_mode(1);
    EXPECT_EQ(history.Query(query).records_size(), 0);
    query.set_package_mode(2);
    EXPECT_EQ(history.Query(query).records_size(), 1);
    auto snapshot = history.Snapshot();
    core::MonitorHistory restored;
    EXPECT_TRUE(restored.Restore(snapshot));
    EXPECT_EQ(restored.Snapshot().records_size(), 2);
    snapshot.mutable_records(1)->set_sequence(snapshot.records(0).sequence());
    EXPECT_FALSE(restored.Restore(snapshot));
    EXPECT_EQ(restored.Snapshot().records_size(), 2);
    restored.Reset(8);
    EXPECT_EQ(restored.Query(query).records_size(), 0);
    restored.Append(record);
    EXPECT_TRUE(restored.Snapshot().next_sequence() > last);
    core::MonitorHistory retained;
    retained.Reset(8);
    record.set_timestamp_ms(1000);
    retained.Append(record);
    record.set_timestamp_ms(2000);
    retained.Append(record);
    record.set_timestamp_ms(3000);
    retained.Append(record);
    EXPECT_EQ(retained.PruneBefore(2500), 2u);
    EXPECT_EQ(retained.Snapshot().records_size(), 1);
    EXPECT_EQ(retained.Snapshot().records(0).timestamp_ms(), 3000);

    EXPECT_TRUE(core::IsAppPrivateRelativePath("Android/data"));
    EXPECT_TRUE(core::IsAppPrivateRelativePath("Android/data/com.example.app/cache/x"));
    EXPECT_TRUE(core::IsAppPrivateRelativePath("Android/obb/com.example.app/main.obb"));
    EXPECT_TRUE(core::IsAppPrivateRelativePath("Android/sandbox/com.example.app"));
    EXPECT_FALSE(core::IsAppPrivateRelativePath("Android/media/com.other.app/a.jpg", "com.example.app"));
    EXPECT_TRUE(core::IsAppPrivateRelativePath("Android/media/com.example.app/a.jpg", "com.example.app"));
    EXPECT_FALSE(core::IsAppPrivateRelativePath("Download/a.txt", "com.example.app"));

    EXPECT_TRUE(core::IsSharedStorageAppPrivatePath("/storage/emulated/0/Android/data/com.example.app/files/a"));
    EXPECT_TRUE(core::IsSharedStorageAppPrivatePath("/storage/emulated/10/Android/obb/com.example.app/main.obb"));
    EXPECT_TRUE(core::IsSharedStorageAppPrivatePath("/storage/emulated/0/Android/media/com.example.app/a.jpg", "com.example.app"));
    EXPECT_FALSE(core::IsSharedStorageAppPrivatePath("/storage/emulated/0/Android/media/com.other.app/a.jpg", "com.example.app"));
    EXPECT_FALSE(core::IsSharedStorageAppPrivatePath("/storage/emulated/0/Pictures/a.jpg", "com.example.app"));
    EXPECT_FALSE(core::IsSharedStorageAppPrivatePath("/data/user/0/com.example.app/files/a", "com.example.app"));

    pkg::MonitorConfig app_only;
    app_only.set_backend(pkg::MONITOR_BACKEND_AUTO);
    app_only.add_roots("/storage/emulated/0");
    EXPECT_TRUE(core::ShouldUseAppOnlyMonitor("/data/adb/storage-isolation", app_only));
    EXPECT_FALSE(core::ShouldUseAppOnlyMonitor("", app_only));
    EXPECT_FALSE(core::ShouldUseAppOnlyMonitor("/data/local/tmp/state", app_only));
    app_only.set_backend(pkg::MONITOR_BACKEND_INOTIFY);
    EXPECT_FALSE(core::ShouldUseAppOnlyMonitor("/data/adb/storage-isolation", app_only));
    app_only.set_backend(pkg::MONITOR_BACKEND_FANOTIFY);
    EXPECT_FALSE(core::ShouldUseAppOnlyMonitor("/data/adb/storage-isolation", app_only));
    app_only.set_backend(pkg::MONITOR_BACKEND_AUTO);
    app_only.set_roots(0, "/storage/emulated/0/Download");
    EXPECT_TRUE(core::ShouldUseAppOnlyMonitor("/data/adb/storage-isolation", app_only));
    app_only.add_roots("/data/local/tmp/custom");
    EXPECT_FALSE(core::ShouldUseAppOnlyMonitor("/data/adb/storage-isolation", app_only));
    return failure_count();
}
}  // namespace tests
}  // namespace yg
