package com.yg.storageisolation.ui

import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.ManagerRule

internal object UserRuleBackup {
    const val VERSION = 2

    fun snapshot(rules: List<ManagerRule>): ManagerBackup = ManagerBackup.newBuilder().setFormatVersion(VERSION)
        .addAllRules(rules.map { rule ->
            // The whitelist already contains the resolved directories from the user's templates.
            if (rule.policy.templateIdsCount == 0) rule
            else rule.toBuilder().setPolicy(rule.policy.toBuilder().clearTemplateIds().clearDirectWhitelistDirs()).build()
        }).build().also(::validate)

    fun validate(backup: ManagerBackup) {
        require(backup.formatVersion == VERSION && backup.rulesCount > 0 &&
            backup == ManagerBackup.newBuilder().setFormatVersion(VERSION).addAllRules(backup.rulesList).build()) {
            "无效的多用户规则备份"
        }
        require(backup.serializedSize <= 1024 * 1024 && backup.rulesCount <= 256) { "多用户备份过大" }
        require(backup.rulesList.distinctBy { key(it) }.size == backup.rulesCount) { "同一用户有重复的应用规则" }
        backup.rulesList.forEach {
            ManagerValidation.rule(it)
            require(it.policy.templateIdsCount == 0) { "多用户备份必须包含已展开的目录规则" }
        }
    }

    fun mapRules(rules: List<ManagerRule>, installed: Map<Int, Map<String, Int>>): List<ManagerRule> =
        rules.mapNotNull { rule ->
            val uid = installed[rule.policy.userId]?.get(rule.policy.packageName) ?: return@mapNotNull null
            rule.toBuilder().setUid(uid).build().also(ManagerValidation::rule)
        }

    fun merge(existing: List<ManagerRule>, restored: List<ManagerRule>): List<ManagerRule> {
        val replacements = restored.associateBy(::key).toMutableMap()
        return existing.map { replacements.remove(key(it)) ?: it } + replacements.values
    }

    private fun key(rule: ManagerRule) = rule.policy.userId to rule.policy.packageName
}
