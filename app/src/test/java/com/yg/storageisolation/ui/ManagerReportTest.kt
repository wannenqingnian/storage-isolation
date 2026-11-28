package com.yg.storageisolation.ui

import org.junit.Assert.assertEquals
import org.junit.Test
import yg.storage_isolation.v1.FolderTemplate
import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.LocalAppRule
import yg.storage_isolation.v1.ManagerRule
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.ExportBackend
import yg.storage_isolation.v1.ExportEngineConfig
import yg.storage_isolation.v1.ExportRule
import yg.storage_isolation.v1.MonitorBackend
import yg.storage_isolation.v1.MonitorConfig
import yg.storage_isolation.v1.StorageLocation

class ManagerReportTest {
    @Test fun `problem report contains core app and service state`() {
        val backup = ManagerBackup.newBuilder()
            .setFormatVersion(1)
            .addRules(ManagerRule.newBuilder().setPolicy(IsolationPolicy.newBuilder().setPackageName("com.example.app").setUserId(0).setStorageLocation(StorageLocation.STORAGE_LOCATION_APP_DATA)).build())
            .setExportConfig(ExportEngineConfig.newBuilder().addRules(ExportRule.newBuilder().setPackageName("com.example.app").setUserId(0).setSourceDir("/data/user/0/com.example.app/files/yg-isolated").setTargetDir("/storage/emulated/0/Pictures/com.example.app").setBackend(ExportBackend.EXPORT_BACKEND_HARD_LINK).build()).build())
            .setMonitorConfig(MonitorConfig.newBuilder().addRoots("/storage/emulated/0/Download").setBackend(MonitorBackend.MONITOR_BACKEND_FANOTIFY).build())
            .addFolderTemplates(FolderTemplate.newBuilder().setId("photos").setTitle("照片").addWhitelistDirs("Pictures").build())
            .addLocalRules(LocalAppRule.newBuilder().setPackageName("com.example.app").setTitle("示例规则").setTrusted(true).setPolicy(IsolationPolicy.newBuilder().setPackageName("com.example.app").setUserId(0).setStorageLocation(StorageLocation.STORAGE_LOCATION_APP_DATA)).build())
            .build()
        val report = ManagerReportFormatter.format(backup)
        val expected = buildString {
            appendLine("Storage Isolation Report")
            appendLine("format_version=1")
            appendLine("package=com.example.app")
            appendLine("user=0")
            appendLine("whitelist=0")
            appendLine("path_mappings=0")
            appendLine("readonly_dirs=0")
            appendLine("monitor_backend=2")
            appendLine("monitor_roots=1")
            appendLine("export_backend=2")
            appendLine("export_target=/storage/emulated/0/Pictures/com.example.app")
        }
        assertEquals(expected.trim(), report.trim())
    }
}
