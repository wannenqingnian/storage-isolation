package com.yg.storageisolation.ui

import yg.storage_isolation.v1.FolderTemplate
import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.LocalAppRule
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.StorageLocation

object LocalRules {
    fun root(policy: IsolationPolicy): String = when (policy.storageLocation) {
        StorageLocation.STORAGE_LOCATION_APP_DATA -> "/data/user/${policy.userId}/${policy.packageName}/files/yg-isolated"
        StorageLocation.STORAGE_LOCATION_APP_CACHE -> "/data/user/${policy.userId}/${policy.packageName}/cache/yg-isolated"
        StorageLocation.STORAGE_LOCATION_EXTERNAL_DATA -> "/data/media/${policy.userId}/Android/data/${policy.packageName}/files/yg-isolated"
        else -> "/data/adb/storage-isolation/isolated/${policy.userId}/${policy.packageName}"
    }

    internal fun moveStoragePaths(config: ManagerBackup, before: IsolationPolicy, after: IsolationPolicy): ManagerBackup {
        val oldRoot = root(before)
        val newRoot = root(after)
        if (oldRoot == newRoot) return config
        fun remap(path: String): String = if (ManagerValidation.within(oldRoot, path)) {
            newRoot + path.removePrefix(oldRoot)
        } else path
        val exports = config.exportConfig.toBuilder()
        for ((index, rule) in config.exportConfig.rulesList.withIndex()) {
            if (rule.packageName == before.packageName && rule.userId == before.userId) {
                exports.setRules(index, rule.toBuilder().setSourceDir(remap(rule.sourceDir)))
            }
        }
        val roots = config.monitorConfig.rootsList.map(::remap).distinct()
        val monitor = config.monitorConfig.toBuilder().clearRoots().addAllRoots(
            roots.filter { root -> roots.none { other -> other != root && ManagerValidation.within(other, root) } }
        )
        return config.toBuilder().setExportConfig(exports).setMonitorConfig(monitor).build()
    }

    fun expand(policy: IsolationPolicy, templates: List<FolderTemplate>): IsolationPolicy {
        if (policy.templateIdsCount == 0) return policy.also(ManagerValidation::policy)
        val byId = templates.associateBy { it.id }
        val directories = policy.directWhitelistDirsList.toMutableList()
        for (id in policy.templateIdsList) directories += (byId[id] ?: error("找不到目录模板：$id")).whitelistDirsList
        return policy.toBuilder().clearWhitelistDirs().addAllWhitelistDirs(directories.distinct()).build().also(ManagerValidation::policy)
    }

    fun withTemplates(policy: IsolationPolicy, ids: Collection<String>, templates: List<FolderTemplate>): IsolationPolicy {
        val direct = if (policy.templateIdsCount > 0) policy.directWhitelistDirsList else policy.whitelistDirsList
        return expand(policy.toBuilder().clearWhitelistDirs().addAllWhitelistDirs(direct)
            .clearDirectWhitelistDirs().addAllDirectWhitelistDirs(direct).clearTemplateIds().addAllTemplateIds(ids).build(), templates)
    }

    fun googleStandardTemplates(): List<FolderTemplate> = listOf(
        FolderTemplate.newBuilder()
            .setId("android_standard_public")
            .setTitle("Android 标准公共目录")
            .addAllWhitelistDirs(
                listOf(
                    "DCIM",
                    "Pictures",
                    "Movies",
                    "Music",
                    "Download",
                    "Documents",
                    "Podcasts",
                    "Audiobooks",
                    "Alarms",
                    "Notifications",
                    "Ringtones",
                    "Recordings",
                ),
            )
            .build(),
        FolderTemplate.newBuilder()
            .setId("android_standard_media")
            .setTitle("标准媒体目录（相册/视频/音乐）")
            .addAllWhitelistDirs(listOf("DCIM", "Pictures", "Movies", "Music"))
            .build(),
        FolderTemplate.newBuilder()
            .setId("android_standard_downloads")
            .setTitle("标准下载与文档")
            .addAllWhitelistDirs(listOf("Download", "Documents"))
            .build(),
    )

    fun refreshTemplates(policy: IsolationPolicy, templates: List<FolderTemplate>, removeMissing: Boolean = false): IsolationPolicy {
        if (policy.templateIdsCount == 0) return policy
        val ids = policy.templateIdsList.filter { id -> templates.any { it.id == id } }
        if (!removeMissing && ids.size != policy.templateIdsCount) return policy
        return withTemplates(policy, ids, templates)
    }

    fun validate(backup: ManagerBackup) {
        require(backup.folderTemplatesCount <= 128 && backup.localRulesCount <= 256) { "目录模板最多 128 个，本地应用规则最多 256 个" }
        require(backup.folderTemplatesList.map { it.id }.distinct().size == backup.folderTemplatesCount) { "目录模板 ID 重复" }
        for (template in backup.folderTemplatesList) {
            require(template.id.matches(Regex("[A-Za-z0-9_-]{1,64}")) && template.title.isNotBlank() && template.title.length <= 128) { "模板名称或 ID 无效" }
            require(ManagerValidation.whitelist(template.whitelistDirsList.joinToString("\n")) == template.whitelistDirsList) { "模板目录无效" }
        }
        require(backup.localRulesList.map { it.packageName }.distinct().size == backup.localRulesCount) { "本地规则中有重复包名" }
        validateNewAppDefaults(backup.newAppDefaults, backup)
        for (rule in backup.localRulesList) validateRule(rule, backup.folderTemplatesList)
    }

    fun validateRule(rule: LocalAppRule, templates: List<FolderTemplate>) {
        require(rule.packageName == rule.policy.packageName && rule.policy.userId == 0) { "本地规则需使用相同包名及可移植的用户 0 策略" }
        require(rule.title.length <= 128 && rule.note.length <= 4096 && rule.author.length <= 128 && rule.updatedMs >= 0) { "本地规则说明过长或时间无效" }
        expand(rule.policy, templates)
        require(rule.templateIdsList == rule.policy.templateIdsList) { "本地规则的模板引用不一致" }
        require(rule.exportsCount <= 32) { "每个本地规则最多 32 条导出规则" }
        for (export in rule.exportsList) {
            require((export.sourceRelative.isEmpty() || ManagerValidation.relative(export.sourceRelative)) && ManagerValidation.relative(export.targetRelative)) { "本地导出规则应使用规范相对路径" }
            require(export.backendValue in 0..2) { "本地导出方式无效" }
        }
    }
}
