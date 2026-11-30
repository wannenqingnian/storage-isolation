package com.yg.storageisolation.ui

import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.ManagerRule
import yg.storage_isolation.v1.ManagerSettings

internal enum class RestoreSection { ISOLATION, EXPORT, MONITOR, NOTIFICATIONS, STARTUP, SETTINGS }

internal fun startupSettings(
    value: ManagerSettings,
    config: ManagerBackup,
    managerUid: Int,
    requireRestoreTargets: Boolean = true,
): ManagerSettings {
    if (requireRestoreTargets) {
        require(!value.restoreExport || config.exportConfig.rulesCount > 0) { "开机恢复导出需要至少一条导出规则" }
        require(!value.restoreMonitor || config.monitorConfig.rootsCount > 0) { "开机恢复监视需要至少一个监视目录" }
    }
    return value.toBuilder().setStartAtBoot(value.startAtBoot).setEarlyStart(value.earlyStart)
        .setRestoreExport(value.restoreExport && config.exportConfig.rulesCount > 0)
        .setRestoreMonitor(value.restoreMonitor && config.monitorConfig.rootsCount > 0).setNotifyNewApps(false)
        .setManagerUid(managerUid).setExportConfig(config.exportConfig).setMonitorConfig(config.monitorConfig).build()
}

internal fun mergePresentationSettings(value: ManagerSettings, local: ManagerBackup): ManagerBackup {
    val exportConfig = if (local.exportConfig.rulesCount > 0) local.exportConfig else value.exportConfig
    val monitorConfig = (if (local.monitorConfig.rootsCount > 0) local.monitorConfig else value.monitorConfig)
        .toBuilder().setRetention(value.monitorConfig.retention).build()
    val settings = value.toBuilder()
        .setNotifyNewApps(local.settings.notifyNewApps)
        .setExportConfig(exportConfig)
        .setMonitorConfig(monitorConfig)
        .build()
    return local.toBuilder()
        .setSettings(settings)
        .setExportConfig(exportConfig)
        .setMonitorConfig(monitorConfig)
        .build()
}

internal fun restoreLocalConfiguration(
    current: ManagerBackup,
    backup: ManagerBackup,
    sections: Set<RestoreSection>,
    currentRules: List<ManagerRule>,
    userId: Int,
): ManagerBackup {
    val next = current.toBuilder()
    val restoreIsolation = RestoreSection.ISOLATION in sections
    if (restoreIsolation) next.clearFolderTemplates().addAllFolderTemplates(backup.folderTemplatesList)
        .clearLocalRules()
    if (RestoreSection.EXPORT in sections) next.setExportConfig(backup.exportConfig)
    if (RestoreSection.MONITOR in sections) next.setMonitorConfig(backup.monitorConfig).setMonitorFilter(backup.monitorFilter)
    if (RestoreSection.NOTIFICATIONS in sections) {
        next.setSettings(current.settings.toBuilder().setNotifyNewApps(backup.settings.notifyNewApps))
        next.setNewAppDefaults(backup.newAppDefaults)
    }
    if (RestoreSection.SETTINGS in sections) {
        require(backup.hasSettings()) { "所选备份未包含界面设置" }
        next.setMonitorConfig(next.monitorConfig.toBuilder()
            .setRetention(backup.monitorConfig.retention).build())
        next.setSettings(next.settings.toBuilder()
            .setThemeMode(backup.settings.themeMode)
            .setDynamicColor(backup.settings.dynamicColor)
            .setAccentColor(backup.settings.accentColor)
            .setLanguageMode(backup.settings.languageMode)
            .setUiScale(backup.settings.uiScale)
            .setFuseFixerEnabled(backup.settings.fuseFixerEnabled)
            .setUpdateCheckOnLaunch(backup.settings.updateCheckOnLaunch)
            .setUpdateChannel(backup.settings.updateChannel)
            .setUpdateRepository(backup.settings.updateRepository)
            .setMonitorConfig(next.monitorConfig).build())
    }
    if (restoreIsolation != (RestoreSection.EXPORT in sections)) {
        val byPackage = (if (restoreIsolation) backup.rulesList else currentRules)
            .filter { it.policy.userId == userId }.associateBy { it.policy.packageName }
        for (rule in next.exportConfig.rulesList.filter { it.userId == userId }) {
            val policy = byPackage[rule.packageName]?.policy ?: IsolationPolicy.newBuilder()
                .setPackageName(rule.packageName).setUserId(userId).build()
            require(ManagerValidation.within(LocalRules.root(policy), rule.sourceDir)) {
                "所选项目的隔离位置与导出规则不一致，请同时恢复隔离规则和文件导出"
            }
        }
    }
    return next.build().also(ManagerValidation::backup)
}
