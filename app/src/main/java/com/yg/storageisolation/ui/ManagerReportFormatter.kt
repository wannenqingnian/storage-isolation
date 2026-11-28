package com.yg.storageisolation.ui

import yg.storage_isolation.v1.ExportEngineConfig
import yg.storage_isolation.v1.ExportRule
import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.ManagerRule
import yg.storage_isolation.v1.MonitorConfig

object ManagerReportFormatter {
    fun format(backup: ManagerBackup): String {
        val policy = if (backup.rulesCount > 0) backup.getRules(0).policy else IsolationPolicy.getDefaultInstance()
        val exports = if (backup.exportConfig.rulesCount > 0) backup.exportConfig.getRules(0) else ExportRule.getDefaultInstance()
        return buildString {
            appendLine("Storage Isolation Report")
            append("format_version=").append(backup.formatVersion).appendLine()
            append("package=").append(policy.packageName).appendLine()
            append("user=").append(policy.userId).appendLine()
            append("whitelist=").append(policy.whitelistDirsCount).appendLine()
            append("path_mappings=").append(policy.pathMappingsCount).appendLine()
            append("readonly_dirs=").append(policy.readonlyDirsCount).appendLine()
            append("monitor_backend=").append(backup.monitorConfig.backendValue).appendLine()
            append("monitor_roots=").append(backup.monitorConfig.rootsCount).appendLine()
            append("export_backend=").append(exports.backendValue).appendLine()
            append("export_target=").append(exports.targetDir).appendLine()
        }
    }
}
