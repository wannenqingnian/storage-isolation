package com.yg.storageisolation.ui

import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.ManagerRule
import yg.storage_isolation.v1.NewAppDefaults
import yg.storage_isolation.v1.StorageLocation

internal data class InstalledApp(val packageName: String, val uid: Int, val firstInstallTime: Long, val system: Boolean) {
    val identity get() = "$packageName:$uid:$firstInstallTime"
}

internal fun validateNewAppDefaults(config: NewAppDefaults, backup: ManagerBackup) {
    require(config.templateIdsCount <= 128 && config.templateIdsList.distinct().size == config.templateIdsCount) { "新应用模板重复或过多" }
    require(config.templateIdsList.all { id -> backup.folderTemplatesList.any { it.id == id } }) { "新应用模板不存在，请同时恢复目录模板或重新选择" }
    require(!config.enabled || config.templateIdsCount > 0) { "请先选择新应用自动使用的模板" }
    if (config.templateIdsCount > 0) LocalRules.expand(IsolationPolicy.newBuilder().setPackageName("com.yg.newapp.validation")
        .addAllTemplateIds(config.templateIdsList).build(), backup.folderTemplatesList)
}

internal fun newAppRule(app: InstalledApp, managerPackage: String, userId: Int, backup: ManagerBackup, rules: List<ManagerRule>): ManagerRule? {
    if (!backup.newAppDefaults.enabled || app.system || app.packageName == managerPackage ||
        app.uid / 100000 != userId || app.uid % 100000 !in 10000..19999 ||
        rules.any { it.policy.packageName == app.packageName && it.policy.userId == userId }) return null
    validateNewAppDefaults(backup.newAppDefaults, backup)
    val policy = LocalRules.expand(IsolationPolicy.newBuilder().setPackageName(app.packageName).setUserId(userId)
        .setStorageLocation(StorageLocation.STORAGE_LOCATION_EXTERNAL_DATA)
        .setProvider(defaultProviderPolicy())
        .addAllTemplateIds(backup.newAppDefaults.templateIdsList).build(), backup.folderTemplatesList)
    return ManagerRule.newBuilder().setUid(app.uid).setPolicy(policy).setDisabled(false).build()
}
