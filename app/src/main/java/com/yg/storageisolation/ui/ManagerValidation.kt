package com.yg.storageisolation.ui

import yg.storage_isolation.v1.ExportBackend
import yg.storage_isolation.v1.ExportEngineConfig
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.ManagerRule
import yg.storage_isolation.v1.ManagerRules
import yg.storage_isolation.v1.MonitorBackend
import yg.storage_isolation.v1.MonitorConfig
import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.PathMapping

object ManagerValidation {
    fun isSupportedDaemonVersion(version: String): Boolean {
        val parts = version.trim().removePrefix("v").substringBefore('-').substringBefore('+').split('.').map { it.toIntOrNull() }
        return parts.size == 3 && parts.all { it != null && it >= 0 } &&
            (parts[0]!! > 0 || parts[1]!! > 8 || (parts[1] == 8 && parts[2]!! >= 4))
    }

    fun requireRuleFormatSupport(current: ManagerRules, updated: List<ManagerRule>) {
        if (!current.moduleInstalled || updated.none { rule -> rule.policy.whitelistDirsList.any { ' ' in it || '"' in it } }) return
        val parts = current.moduleVersion.trim().removePrefix("v").substringBefore('-').substringBefore('+').split('.').map { it.toIntOrNull() }
        val supported = parts.size == 3 && parts.all { it != null && it >= 0 } &&
            (parts[0]!! > 0 || parts[1]!! > 8 || parts[1] == 8 && parts[2]!! >= 2)
        require(supported) { "请先更新配套模块至 0.8.2 或更新版并重启，再保存含空格或引号的目录" }
    }
    internal fun relativeRule(path: String, allowExclusion: Boolean): Boolean {
        val value = if (allowExclusion && path.startsWith('!')) path.drop(1) else path
        return value.isNotEmpty() && (allowExclusion || !path.startsWith('!')) && value.length < 4096 &&
            !value.startsWith(".yg-") && value.split('/').all { part ->
                part.isNotEmpty() && part != "." && part != ".." && part.length <= 255 &&
                    part.none { it < ' ' || it == '\u007f' || it == '\\' }
            }
    }

    fun relative(path: String): Boolean = path.isNotEmpty() && path.length < 4096 &&
        !path.contains('*') && !path.contains('?') && !path.startsWith('!') &&
        path.split('/').all { part ->
            part.isNotEmpty() && part != "." && part != ".." && part.length <= 255 &&
                part.none { it < ' ' || it == '\u007f' || it == '\\' }
        }

    fun absolute(path: String): Boolean = path.startsWith('/') && relative(path.drop(1))

    fun within(root: String, path: String): Boolean = path == root || path.startsWith("$root/")

    fun whitelist(text: String): List<String> {
        val values = text.lines().map(String::trim).filter(String::isNotEmpty)
        require(values.size <= 128) { "白名单最多 128 个目录" }
        require(values.distinct().size == values.size) { "白名单中有重复目录" }
        require(values.all { relativeRule(it, allowExclusion = true) }) {
            "请输入相对目录；可用 *、? 通配或以 ! 开头排除；不能包含空段、.、.. 或控制字符"
        }
        require(values.none { it == "!" }) { "排除规则不能为空" }
        require(values.isEmpty() || values.any { !it.startsWith('!') }) { "白名单不能只包含排除规则" }
        return values
    }

    fun readonly(text: String): List<String> {
        val values = text.lines().map(String::trim).filter(String::isNotEmpty)
        require(values.size <= 128) { "只读目录最多 128 个" }
        require(values.distinct().size == values.size) { "只读目录中有重复项" }
        require(values.all { relativeRule(it, allowExclusion = false) }) {
            "只读目录应使用相对路径，可用 * 或 ?，不能以 ! 开头"
        }
        return values
    }

    fun mappings(text: String): List<PathMapping> {
        val values = text.lines().map(String::trim).filter(String::isNotEmpty)
        require(values.size <= 64) { "路径映射最多 64 个" }
        return values.map { line ->
            val separator = line.indexOf("->")
            require(separator > 0 && separator + 2 < line.length) { "路径映射格式应为 请求目录 -> 目标目录" }
            val request = line.substring(0, separator).trim()
            val final = line.substring(separator + 2).trim()
            require(request.isNotEmpty() && final.isNotEmpty() && request != final) { "映射两侧目录不能为空或相同" }
            PathMapping.newBuilder().setRequestPath(request).setFinalPath(final).build()
        }
    }

    fun rule(rule: ManagerRule) {
        require(rule.uid >= 0 && rule.uid % 100000 in 10000..19999 && rule.uid / 100000 == rule.policy.userId) { "应用 UID 或用户无效" }
        policy(rule.policy)
    }

    fun policy(policy: IsolationPolicy) {
        require(policy.publishedDirsCount == 0) { "内部共享信息不能作为用户规则保存" }
        require(policy.packageName.matches(Regex("[A-Za-z_][A-Za-z0-9_]*(\\.[A-Za-z_][A-Za-z0-9_]*)+"))) { "应用包名无效" }
        require(policy.userId in 0..21474 && policy.storageLocationValue in 0..3) { "用户或存储位置无效" }
        require(whitelist(policy.whitelistDirsList.joinToString("\n")) == policy.whitelistDirsList &&
            whitelist(policy.directWhitelistDirsList.joinToString("\n")) == policy.directWhitelistDirsList) { "白名单包含空项或多余空白" }
        require(policy.templateIdsCount <= 32 && policy.templateIdsList.distinct().size == policy.templateIdsCount &&
            policy.templateIdsList.all { it.matches(Regex("[A-Za-z0-9_-]{1,64}")) }) { "模板引用无效" }
        require(policy.sharedFoldersCount <= 32) { "共享目录最多 32 个" }
        val targets = policy.whitelistDirsList.toMutableList()
        for (share in policy.sharedFoldersList) {
            require(share.ownerPackage != policy.packageName && share.ownerPackage.matches(Regex("[A-Za-z_][A-Za-z0-9_]*(\\.[A-Za-z_][A-Za-z0-9_]*)+"))) { "共享来源应用无效" }
            require(relative(share.sourceDir) && relative(share.targetDir) && !share.sourceDir.startsWith(".yg-") && !share.targetDir.startsWith(".yg-")) { "共享目录应使用规范相对路径" }
            require(targets.none { within(it, share.targetDir) || within(share.targetDir, it) }) { "共享位置不能与可访问目录或其他共享位置重叠" }
            targets += share.targetDir
        }
        require(policy.pathMappingsCount <= 64) { "路径映射最多 64 个" }
        val mappingRequests = mutableListOf<String>()
        for (mapping in policy.pathMappingsList) {
            require(relative(mapping.requestPath) && relative(mapping.finalPath) &&
                mapping.requestPath != mapping.finalPath &&
                !mapping.requestPath.startsWith(".yg-") && !mapping.finalPath.startsWith(".yg-")) { "路径映射应使用规范相对路径" }
            require(policy.sharedFoldersList.none { within(it.targetDir, mapping.requestPath) || within(mapping.requestPath, it.targetDir) }) { "映射请求目录不能与共享目录重叠" }
            require(mapping.requestPath !in mappingRequests) { "映射请求目录不能重复" }
            mappingRequests += mapping.requestPath
        }
        require(readonly(policy.readonlyDirsList.joinToString("\n")) == policy.readonlyDirsList) {
            "只读目录包含空项或多余空白"
        }
        for (target in listOf(policy.provider.mediaTargetDir, policy.provider.downloadTargetDir)) {
            require(target.isEmpty() || relative(target)) { "媒体或下载目标目录无效" }
        }
    }

    fun exports(config: ExportEngineConfig) {
        require(config.rulesCount <= 128) { "导出规则最多 128 条" }
        require(config.maxQueueEvents in 0..65536 && config.maxWatches in 0..65536 && config.logMaxFiles in 0..16 &&
            config.logMaxBytes in 0..67108864L) { "导出资源配置超出限制" }
        for (item in config.rulesList) {
            require(absolute(item.sourceDir) && absolute(item.targetDir)) { "请输入规范的绝对路径，末尾不要加 /" }
            require(item.userId >= 0 && item.packageName.matches(Regex("[A-Za-z_][A-Za-z0-9_]*(\\.[A-Za-z_][A-Za-z0-9_]*)+"))) { "导出应用无效" }
            require(item.backend in listOf(ExportBackend.EXPORT_BACKEND_AUTO, ExportBackend.EXPORT_BACKEND_ATOMIC_COPY, ExportBackend.EXPORT_BACKEND_HARD_LINK)) { "导出方式无效" }
            for (other in config.rulesList) {
                require(!within(item.sourceDir, other.targetDir) && !within(other.targetDir, item.sourceDir)) { "来源和目标不能相互包含，避免导出循环" }
            }
        }
        for (i in 0 until config.rulesCount) for (j in 0 until i) {
            val a = config.getRules(i)
            val b = config.getRules(j)
            require(!within(a.sourceDir, b.sourceDir) && !within(b.sourceDir, a.sourceDir) &&
                !within(a.targetDir, b.targetDir) && !within(b.targetDir, a.targetDir)) { "不同导出规则的来源或目标不能相互包含" }
        }
    }

    fun backup(value: ManagerBackup) {
        require(value.formatVersion == 1) { "不支持此备份版本" }
        require(value.monitorFilter.packageMode in 0..2 && value.monitorFilter.resultFilter in 0..4 &&
            value.monitorFilter.packagesCount <= 256 && value.monitorFilter.pathKeyword.length <= 4096 &&
            value.monitorFilter.packagesList.all { it.matches(Regex("[A-Za-z_][A-Za-z0-9_]*(\\.[A-Za-z_][A-Za-z0-9_]*)+")) }) { "监视筛选条件无效" }
        require(value.serializedSize <= 1024 * 1024 && value.rulesCount <= 256) { "备份过大" }
        LocalRules.validate(value)
        value.rulesList.forEach(::rule)
        require(value.rulesList.map { it.uid to it.policy.packageName }.distinct().size == value.rulesCount) { "备份含重复应用规则" }
        exports(value.exportConfig)
        val monitor = value.monitorConfig
        require(monitor.rootsCount <= 32 && monitor.rootsList.all(::absolute)) { "监视目录无效或超过 32 个" }
        require(monitor.maxEvents in 0..4096 && monitor.maxWatches in 0..4096) { "监视资源配置超出限制" }
        require(monitor.backend in listOf(MonitorBackend.MONITOR_BACKEND_AUTO, MonitorBackend.MONITOR_BACKEND_INOTIFY, MonitorBackend.MONITOR_BACKEND_FANOTIFY)) { "监视后端无效" }
        require(monitor.retentionValue in 0..7) { "监视保留期限无效" }
        for (i in 0 until monitor.rootsCount) for (j in 0 until i) {
            require(!within(monitor.getRoots(i), monitor.getRoots(j)) && !within(monitor.getRoots(j), monitor.getRoots(i))) { "监视目录不能重复或互相包含" }
        }
        if (value.hasSettings()) {
            val settings = value.settings
            require(settings.themeMode in 0..3 && settings.languageMode in 0..2 &&
                settings.updateChannel in 0..1) { "界面设置无效" }
            require(settings.uiScale == 0f || settings.uiScale in 0.75f..1.5f) { "界面缩放无效" }
            require(settings.updateRepository.isBlank() ||
                settings.updateRepository == UpdateChecker.normalizeRepository(settings.updateRepository)) {
                "更新仓库应填写为 owner/repository"
            }
        }
    }

    fun configurationBackup(value: ManagerBackup) {
        backup(value)
        require(value.hasSettings() || value.rulesCount > 0 || value.hasExportConfig() ||
            value.hasMonitorConfig() || value.hasMonitorFilter() || value.hasNewAppDefaults()) { "这是目录模板文件，请在“目录模板”页导入" }
    }

    fun effectiveExports(config: ExportEngineConfig): ExportEngineConfig = config.toBuilder()
        .setMaxQueueEvents(if (config.maxQueueEvents == 0) 1024 else config.maxQueueEvents)
        .setMaxWatches(if (config.maxWatches == 0) 4096 else config.maxWatches)
        .setLogMaxBytes(if (config.logMaxBytes == 0L) 1048576 else config.logMaxBytes)
        .setLogMaxFiles(if (config.logMaxFiles == 0) 3 else config.logMaxFiles).build()

    fun effectiveMonitor(config: MonitorConfig): MonitorConfig = config.toBuilder()
        .setMaxEvents(if (config.maxEvents == 0) 1024 else config.maxEvents)
        .setMaxWatches(if (config.maxWatches == 0) 2048 else config.maxWatches).build()
}
