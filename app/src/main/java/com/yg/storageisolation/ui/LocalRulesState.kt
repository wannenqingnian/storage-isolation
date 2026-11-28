package com.yg.storageisolation.ui

import android.net.Uri
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import yg.storage_isolation.v1.ExportRule
import yg.storage_isolation.v1.FolderTemplate
import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.LocalAppRule
import yg.storage_isolation.v1.LocalExportRule
import yg.storage_isolation.v1.ManagerBackup

fun ManagerState.savePolicy(app: ManagedApp, enabled: Boolean, policy: IsolationPolicy) = task {
    val stopped = savePolicyNow(app, enabled, LocalRules.expand(policy, local.folderTemplatesList))
    notice = if (stopped) "应用设置已保存，目标应用已停止；下次打开时生效"
        else "应用设置已保存；未能自动停止目标应用，请手动重新打开"
}

fun ManagerState.saveTemplate(template: FolderTemplate) = task("目录模板已保存") {
    val next = local.toBuilder().clearFolderTemplates().addAllFolderTemplates(local.folderTemplatesList.filterNot { it.id == template.id } + template).build()
    ManagerValidation.backup(next)
    val changed = if (!connected) rules.rulesList else rules.rulesList.map { rule ->
        if (rule.policy.userId == userId && template.id in rule.policy.templateIdsList) rule.toBuilder().setPolicy(LocalRules.expand(rule.policy, next.folderTemplatesList)).build() else rule
    }
    if (connected && changed != rules.rulesList) writeRules(changed)
    persist(next)
}

fun ManagerState.deleteTemplate(template: FolderTemplate) = task {
    val templates = local.folderTemplatesList.filterNot { it.id == template.id }
    val entries = local.localRulesList.map { entry ->
        val ids = entry.policy.templateIdsList.filterNot { it == template.id }
        entry.toBuilder().setPolicy(LocalRules.withTemplates(entry.policy, ids, templates)).clearTemplateIds().addAllTemplateIds(ids).build()
    }
    val remaining = local.newAppDefaults.templateIdsList.filterNot { it == template.id }
    val stoppedAutoConfiguration = local.newAppDefaults.enabled && remaining.isEmpty()
    val defaults = local.newAppDefaults.toBuilder().clearTemplateIds().addAllTemplateIds(remaining)
        .setEnabled(local.newAppDefaults.enabled && remaining.isNotEmpty())
    val next = local.toBuilder().clearFolderTemplates().addAllFolderTemplates(templates).clearLocalRules().addAllLocalRules(entries).setNewAppDefaults(defaults).build()
    ManagerValidation.backup(next)
    val changed = if (!connected) rules.rulesList else rules.rulesList.map { rule ->
        if (rule.policy.userId == userId && template.id in rule.policy.templateIdsList) rule.toBuilder().setPolicy(LocalRules.withTemplates(rule.policy, rule.policy.templateIdsList.filterNot { it == template.id }, templates)).build() else rule
    }
    if (connected && changed != rules.rulesList) writeRules(changed)
    persist(next)
    NewAppAutomation.sync(context, next.newAppDefaults.enabled)
    notice = if (stoppedAutoConfiguration) "模板已删除；没有预选模板，新应用自动配置已停用"
        else if (connected) "目录模板已删除，关联应用将在重启后使用剩余目录" else "已删除本地模板，应用已使用的目录快照仍保留"
}

fun ManagerState.saveLocalRule(rule: LocalAppRule) = task("本地应用规则已保存") {
    val entry = rule.toBuilder().setUpdatedMs(System.currentTimeMillis()).build()
    LocalRules.validateRule(entry, local.folderTemplatesList)
    persist(local.toBuilder().clearLocalRules().addAllLocalRules(local.localRulesList.filterNot { it.packageName == entry.packageName } + entry).build())
}

fun ManagerState.deleteLocalRule(rule: LocalAppRule) = task("本地规则已删除；已配置的应用保持原设置") {
    persist(local.toBuilder().clearLocalRules().addAllLocalRules(local.localRulesList.filterNot { it.packageName == rule.packageName }).build())
}

fun ManagerState.currentLocalRule(app: ManagedApp): LocalAppRule {
    val publicRoot = "/storage/emulated/${app.uid / 100000}"
    val policy = policyFor(app)
    val previous = local.localRulesList.firstOrNull { it.packageName == app.packageName }
    val entry = (previous?.toBuilder() ?: LocalAppRule.newBuilder().setPackageName(app.packageName).setTitle(app.name))
        .setPolicy(policy.toBuilder().setUserId(0)).clearTemplateIds().addAllTemplateIds(policy.templateIdsList).clearExports()
    val privateRoot = LocalRules.root(policy)
    for (rule in local.exportConfig.rulesList.filter { it.packageName == app.packageName && it.userId == app.uid / 100000 }) {
        require(ManagerValidation.within(privateRoot, rule.sourceDir) && ManagerValidation.within(publicRoot, rule.targetDir)) { "现有导出规则不属于此应用的当前存储位置" }
        entry.addExports(LocalExportRule.newBuilder().setSourceRelative(rule.sourceDir.removePrefix(privateRoot).removePrefix("/"))
            .setTargetRelative(rule.targetDir.removePrefix(publicRoot).removePrefix("/")).setBackend(rule.backend).setPropagateDelete(rule.propagateDelete))
    }
    return entry.build()
}

fun ManagerState.applyLocalRule(rule: LocalAppRule, app: ManagedApp) = task {
    val publicRoot = "/storage/emulated/${app.uid / 100000}"
    check(!exporter.metrics.running) { "请先停止导出，再应用包含导出设置的本地规则" }
    LocalRules.validateRule(rule, local.folderTemplatesList)
    val policy = LocalRules.expand(rule.policy.toBuilder().setUserId(app.uid / 100000).build(), local.folderTemplatesList)
    val exports = local.exportConfig.toBuilder().clearRules().addAllRules(local.exportConfig.rulesList.filterNot { it.packageName == app.packageName && it.userId == app.uid / 100000 })
    for (item in rule.exportsList) exports.addRules(ExportRule.newBuilder().setPackageName(app.packageName).setUserId(app.uid / 100000)
        .setSourceDir(LocalRules.root(policy) + if (item.sourceRelative.isEmpty()) "" else "/${item.sourceRelative}")
        .setTargetDir("$publicRoot/${item.targetRelative}").setBackend(item.backend).setPropagateDelete(item.propagateDelete))
    val next = local.toBuilder().setExportConfig(exports).build()
    ManagerValidation.backup(next)
    val stopped = savePolicyNow(app, true, policy, next)
    notice = if (stopped) "本地规则已应用，目标应用已停止；导出需手动启动"
        else "本地规则已应用；未能自动停止目标应用，请手动重新打开"
}

suspend fun readRuleLibrary(context: android.content.Context, uri: Uri): ManagerBackup = withContext(Dispatchers.IO) {
    val bytes = context.contentResolver.openInputStream(uri)?.use { it.readBytesBounded() } ?: error("无法读取本地规则库")
    ManagerBackup.parseFrom(bytes).also {
        ManagerValidation.backup(it)
        require(it.folderTemplatesCount > 0 || it.localRulesCount > 0) { "文件中没有目录模板或本地规则" }
    }
}

internal fun java.io.InputStream.readBytesBounded(): ByteArray {
    val output = java.io.ByteArrayOutputStream()
    val buffer = ByteArray(8192)
    while (true) {
        val count = read(buffer)
        if (count < 0) break
        require(output.size() + count <= 1024 * 1024) { "规则库超过 1 MiB" }
        output.write(buffer, 0, count)
    }
    return output.toByteArray()
}

fun ManagerState.exportLibrary(uri: Uri) = task("本地规则库已导出") {
    val backup = ManagerBackup.newBuilder().setFormatVersion(1).addAllFolderTemplates(local.folderTemplatesList).addAllLocalRules(local.localRulesList).build()
    ManagerValidation.backup(backup)
    withContext(Dispatchers.IO) { context.contentResolver.openOutputStream(uri, "wt")?.use { backup.writeTo(it) } ?: error("无法写入规则库文件") }
}

fun ManagerState.importLibrary(backup: ManagerBackup, replace: Boolean) = task {
    ManagerValidation.backup(backup)
    val templates = if (replace) backup.folderTemplatesList else (local.folderTemplatesList + backup.folderTemplatesList).associateBy { it.id }.values.toList()
    val entries = if (replace) backup.localRulesList else (local.localRulesList + backup.localRulesList).associateBy { it.packageName }.values.toList()
    val next = local.toBuilder().clearFolderTemplates().addAllFolderTemplates(templates).clearLocalRules().addAllLocalRules(entries).build()
    ManagerValidation.backup(next)
    val changed = if (!connected) rules.rulesList else rules.rulesList.map { rule ->
        if (rule.policy.userId == userId) rule.toBuilder().setPolicy(LocalRules.refreshTemplates(rule.policy, templates, replace)).build() else rule
    }
    if (connected && changed != rules.rulesList) writeRules(changed)
    persist(next)
    notice = if (connected) "本地规则库已导入，应用规则需手动应用" else "本地规则库已离线导入，应用规则需手动应用"
}

fun ManagerState.exportReport(uri: Uri) = task("问题报告已导出") {
    val report = buildString {
        appendLine("Storage Isolation Report")
        append("version=").append(context.packageManager.getPackageInfo(context.packageName, 0).versionName ?: "unknown").appendLine()
        append("android=").append(android.os.Build.VERSION.RELEASE).append(" / API ").append(android.os.Build.VERSION.SDK_INT).appendLine()
        append("user=").append(userId).appendLine()
        append("connected=").append(connected).appendLine()
        append("daemon=").append(daemonVersion).appendLine()
        append("ping=").append(ping).appendLine()
        append("notice=").append(notice.ifEmpty { lastError }).appendLine()
        append("settings.startAtBoot=").append(settings.startAtBoot).appendLine()
        append("settings.notifyNewApps=").append(settings.notifyNewApps).appendLine()
        append("settings.earlyStart=").append(settings.earlyStart).appendLine()
        append("moduleInstalled=").append(rules.moduleInstalled).appendLine()
        append("moduleDisabled=").append(rules.moduleDisabled).appendLine()
        append("moduleVersion=").append(rules.moduleVersion).appendLine()
        append("exporter.running=").append(exporter.metrics.running).appendLine()
        append("exporter.lastError=").append(exporter.metrics.lastError).appendLine()
        append("monitor.running=").append(monitor.metrics.running).appendLine()
        append("monitor.backend=").append(monitor.metrics.backend).appendLine()
        append("monitor.lastError=").append(monitor.metrics.lastError).appendLine()
        append("localRules=").append(local.localRulesCount).appendLine()
        append("folderTemplates=").append(local.folderTemplatesCount).appendLine()
        append("exportRules=").append(local.exportConfig.rulesCount).appendLine()
        append("monitorRoots=").append(local.monitorConfig.rootsCount).appendLine()
        append("installedApps=").append(apps.size).appendLine()
        append("runtimeProcesses=").append(runtime.processesCount).appendLine()
        append("retainedRecords=").append(monitor.metrics.retainedRecords).appendLine()
    }
    withContext(Dispatchers.IO) {
        context.contentResolver.openOutputStream(uri, "wt")?.use { it.write(report.toByteArray(Charsets.UTF_8)) } ?: error("无法写入问题报告")
    }
}
