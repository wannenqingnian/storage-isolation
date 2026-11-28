package com.yg.storageisolation.ui

import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Checkbox
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.runtime.toMutableStateList
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import java.util.UUID
import yg.storage_isolation.v1.ExportBackend
import yg.storage_isolation.v1.FolderTemplate
import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.LocalAppRule
import yg.storage_isolation.v1.LocalExportRule
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.PathMapping
import yg.storage_isolation.v1.ProviderPolicy
import yg.storage_isolation.v1.SharedFolder
import yg.storage_isolation.v1.StorageLocation

internal class PolicyDraft(val initial: IsolationPolicy) {
    var directories by mutableStateOf((if (initial.templateIdsCount == 0) initial.whitelistDirsList else initial.directWhitelistDirsList).joinToString("\n"))
    var templateIds by mutableStateOf(initial.templateIdsList.toSet())
    var location by mutableStateOf(initial.storageLocationValue)
    val shared = initial.sharedFoldersList.toMutableStateList()
    var restrictMedia by mutableStateOf(initial.provider.restrictMedia)
    var restrictDownloads by mutableStateOf(initial.provider.restrictDownloads)
    var mediaTarget by mutableStateOf(initial.provider.mediaTargetDir)
    var downloadTarget by mutableStateOf(initial.provider.downloadTargetDir)
    var rename by mutableStateOf(initial.repairRename)
    var interaction by mutableStateOf(initial.repairInteraction)
    var restoreMounts by mutableStateOf(initial.restoreMounts)
    val pathMappings = initial.pathMappingsList.toMutableStateList()
    val readonlyDirs = initial.readonlyDirsList.toMutableStateList()

    fun setReadonlySelection(selected: List<String>) {
        val deduplicated = selected.map(String::trim).filter(String::isNotEmpty).distinct()
        val normalized = ManagerValidation.readonly(deduplicated.joinToString("\n"))
        readonlyDirs.clear()
        readonlyDirs.addAll(normalized)
    }

    fun build(packageName: String, user: Int, templates: List<FolderTemplate>): IsolationPolicy {
        val direct = ManagerValidation.whitelist(directories)
        val readonlyValidated = ManagerValidation.readonly(readonlyDirs.joinToString("\n"))
        return LocalRules.expand(
            initial.toBuilder().setPackageName(packageName).setUserId(user)
                .clearWhitelistDirs().addAllWhitelistDirs(direct).clearDirectWhitelistDirs().addAllDirectWhitelistDirs(direct)
                .clearTemplateIds().addAllTemplateIds(templateIds.sorted()).clearSharedFolders().addAllSharedFolders(shared)
                .clearPathMappings().addAllPathMappings(pathMappings)
                .clearReadonlyDirs().addAllReadonlyDirs(readonlyValidated)
                .setStorageLocation(StorageLocation.forNumber(location) ?: error("存储位置无效"))
                .setProvider(
                    ProviderPolicy.newBuilder()
                        .setRestrictMedia(restrictMedia)
                        .setRestrictDownloads(restrictDownloads)
                        .setMediaTargetDir(mediaTarget.trim())
                        .setDownloadTargetDir(downloadTarget.trim()),
                )
                .setRepairRename(rename).setRepairInteraction(interaction).setRestoreMounts(restoreMounts).build(),
            templates,
        )
    }
}

internal fun buildPathMappingOrNull(
    requestPath: String,
    finalPath: String,
    existingRequests: Set<String>,
): Result<PathMapping> = runCatching {
    val request = requestPath.trim()
    val target = finalPath.trim()
    require(ManagerValidation.relative(request) && ManagerValidation.relative(target)) { "请选择请求目录和目标公共目录" }
    require(request != target) { "请求目录和目标目录不能相同" }
    require(!request.startsWith(".yg-") && !target.startsWith(".yg-")) { "路径映射不能指向内部目录" }
    require(request !in existingRequests) { "该请求目录已存在映射规则" }
    PathMapping.newBuilder().setRequestPath(request).setFinalPath(target).build()
}

@Composable
internal fun PolicyFields(state: ManagerState, draft: PolicyDraft, app: ManagedApp? = null) {
    var addingShare by remember { mutableStateOf(false) }
    var pickingDirectory by remember { mutableStateOf(false) }
    var addingMapping by remember { mutableStateOf(false) }
    var pickingReadonly by remember { mutableStateOf(false) }
    var pickingMediaTarget by remember { mutableStateOf(false) }
    var pickingDownloadTarget by remember { mutableStateOf(false) }
    var manual by remember { mutableStateOf(false) }
    var advanced by remember { mutableStateOf(false) }

    SectionCard {
        Heading("可访问目录")
        AppText(draft.directories.lines().filter(String::isNotBlank).joinToString("、").ifEmpty { "尚未选择" }, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            OutlinedButton(onClick = { pickingDirectory = true }, enabled = state.connected) { AppText("选择文件夹") }
            TextButton(onClick = { manual = !manual }) { AppText(if (manual) "收起手动编辑" else "手动编辑路径") }
        }
        if (manual) OutlinedTextField(
            draft.directories,
            { draft.directories = it },
            Modifier.fillMaxWidth(),
            minLines = 2,
            label = { AppText("目录路径，每行一个") },
            supportingText = { AppText("支持 Pictures/*、Photo?.jpg；用 !Pictures/Private 排除子目录") },
        )
        if (state.local.folderTemplatesCount > 0 || draft.templateIds.isNotEmpty()) {
            HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
            AppText("使用目录模板", style = MaterialTheme.typography.titleSmall)
            val ids = state.local.folderTemplatesList.map { it.id } + draft.templateIds.filter { id -> state.local.folderTemplatesList.none { it.id == id } }
            for (id in ids.distinct()) Row(
                Modifier.fillMaxWidth().clickable {
                    draft.templateIds = if (id in draft.templateIds) draft.templateIds - id else draft.templateIds + id
                },
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Checkbox(id in draft.templateIds, null)
                AppText(state.local.folderTemplatesList.firstOrNull { it.id == id }?.title ?: "未导入的模板：$id")
            }
        }
    }

    SectionCard {
        Heading("跨应用共享文件夹", "只共享明确选择的目录；只读共享不允许通过该视图写入")
        for ((index, share) in draft.shared.withIndex()) {
            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                Column(Modifier.weight(1f)) {
                    AppText("${share.ownerPackage}：${share.sourceDir}", style = MaterialTheme.typography.bodyMedium)
                    AppText("显示为 ${share.targetDir} · ${if (share.readOnly) "只读" else "读写"}", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
                TextButton(onClick = { draft.shared.removeAt(index) }) { AppText("移除此共享目录") }
            }
        }
        OutlinedButton(onClick = { addingShare = true }, enabled = draft.shared.size < 32) { AppText("添加共享目录") }
    }

    SectionCard {
        Heading("系统提供程序与高级设置")
        AppText("隔离开启后，文件系统、媒体库、下载与系统文件选择器均始终遵守可访问目录限制。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        TextButton(onClick = { advanced = !advanced }) { AppText(if (advanced) "收起高级设置" else "展开存储位置、映射、只读与兼容设置") }
        if (advanced) {
            HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
            Heading("隔离存储位置")
            for ((value, label) in listOf(0 to "软件管理的独立空间", 1 to "应用数据目录", 2 to "应用缓存目录", 3 to "应用外部数据目录")) {
                Row(Modifier.fillMaxWidth().clickable { draft.location = value }, verticalAlignment = Alignment.CenterVertically) {
                    Checkbox(draft.location == value, null); AppText(label)
                }
            }
            AppText("更改位置前请停止导出和监视。指向旧隔离目录的配置会更新到新位置。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
            Heading("路径映射", "把应用请求的目录显示为另一个公共目录；映射优先于白名单")
            if (draft.pathMappings.isEmpty()) {
                AppText("尚未添加路径映射", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            } else {
                for ((index, mapping) in draft.pathMappings.withIndex()) {
                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                        AppText("${mapping.requestPath} → ${mapping.finalPath}", Modifier.weight(1f), style = MaterialTheme.typography.bodyMedium)
                        TextButton(onClick = { draft.pathMappings.removeAt(index) }) { AppText("移除") }
                    }
                }
            }
            OutlinedButton(onClick = { addingMapping = true }, enabled = state.connected && draft.pathMappings.size < 64) {
                AppText("添加路径映射")
            }

            HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
            Heading("只读目录", "只读限制同时覆盖系统媒体和文档访问")
            if (draft.readonlyDirs.isEmpty()) {
                AppText("未设置只读目录", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            } else {
                for (dir in draft.readonlyDirs.toList()) {
                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                        AppText(dir, Modifier.weight(1f), style = MaterialTheme.typography.bodyMedium)
                        TextButton(onClick = { draft.readonlyDirs.remove(dir) }) { AppText("移除") }
                    }
                }
            }
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedButton(onClick = { pickingReadonly = true }, enabled = state.connected) { AppText("选择只读目录") }
                if (draft.readonlyDirs.isNotEmpty()) {
                    TextButton(onClick = { draft.readonlyDirs.clear() }) { AppText("清空") }
                }
            }

            HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
            Heading("媒体文件保存目录", "限制应用保存图片、视频、音频的默认公共目录；可留空")
            AppText(
                draft.mediaTarget.ifEmpty { "未指定（使用默认目录）" },
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedButton(onClick = { pickingMediaTarget = true }, enabled = state.connected) {
                    AppText(if (draft.mediaTarget.isEmpty()) "选择目录" else "更改目录")
                }
                if (draft.mediaTarget.isNotEmpty()) {
                    TextButton(onClick = { draft.mediaTarget = "" }) { AppText("清除") }
                }
            }

            HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
            Heading("下载保存目录", "限制应用写入公共下载时的默认目标目录；可留空")
            AppText(
                draft.downloadTarget.ifEmpty { "未指定（使用默认目录）" },
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedButton(onClick = { pickingDownloadTarget = true }, enabled = state.connected) {
                    AppText(if (draft.downloadTarget.isEmpty()) "选择目录" else "更改目录")
                }
                if (draft.downloadTarget.isNotEmpty()) {
                    TextButton(onClick = { draft.downloadTarget = "" }) { AppText("清除") }
                }
            }

            HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
            Heading("兼容设置")
            ToggleLine("修复跨存储重命名", draft.rename) { draft.rename = it }
            AppText("本项目 API 30+；原版该项仅在 API 29 及以下生效，此处仅保存备份设置。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            ToggleLine("旧版文件共享兼容设置（仅备份）", draft.interaction) { draft.interaction = it }
            ToggleLine("自动恢复被改变的隔离挂载", draft.restoreMounts) { draft.restoreMounts = it }
        }
    }
    SectionCard {
        Heading("系统提供程序限制")
        ToggleLine("限制媒体库（MediaStore）访问", draft.restrictMedia) { draft.restrictMedia = it }
        AppText(
            "过滤该应用通过系统媒体库查询或写入公共相册与音视频。系统相机等依赖原始媒体库写入（如 ProXDR）的应用建议关闭。",
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
        ToggleLine("限制下载管理器访问", draft.restrictDownloads) { draft.restrictDownloads = it }
        AppText(
            "限制该应用通过系统下载提供程序访问未放行的下载目录。",
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
    }

    if (addingShare) ShareEditor(state, draft.initial.userId, draft.initial.packageName) { value -> if (value != null) draft.shared += value; addingShare = false }
    if (pickingDirectory) DirectoryPicker(state, userId = draft.initial.userId, initialSelection = draft.directories.lines().map(String::trim).filter(String::isNotEmpty)) { value ->
        if (value != null) draft.directories = value.joinToString("\n")
        pickingDirectory = false
    }
    if (addingMapping) {
        PathMappingEditor(
            state = state,
            userId = draft.initial.userId,
            app = app,
            existingRequests = draft.pathMappings.map { it.requestPath }.toSet(),
        ) { value ->
            if (value != null) draft.pathMappings += value
            addingMapping = false
        }
    }
    if (pickingReadonly) {
        DirectoryPicker(
            state = state,
            userId = draft.initial.userId,
            initialSelection = draft.readonlyDirs.toList(),
            title = "选择只读目录",
        ) { value ->
            if (value != null) draft.setReadonlySelection(value)
            pickingReadonly = false
        }
    }
    if (pickingMediaTarget) {
        DirectoryPicker(
            state = state,
            userId = draft.initial.userId,
            title = "选择媒体保存目录",
        ) { value ->
            value?.singleOrNull()?.let { draft.mediaTarget = it }
            pickingMediaTarget = false
        }
    }
    if (pickingDownloadTarget) {
        DirectoryPicker(
            state = state,
            userId = draft.initial.userId,
            title = "选择下载保存目录",
        ) { value ->
            value?.singleOrNull()?.let { draft.downloadTarget = it }
            pickingDownloadTarget = false
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun PathMappingEditor(
    state: ManagerState,
    userId: Int,
    app: ManagedApp?,
    existingRequests: Set<String>,
    done: (PathMapping?) -> Unit,
) {
    var requestPath by remember { mutableStateOf("") }
    var targetPath by remember { mutableStateOf("") }
    var pickingRequestPublic by remember { mutableStateOf(false) }
    var pickingRequestIsolated by remember { mutableStateOf(false) }
    var pickingTarget by remember { mutableStateOf(false) }
    val preview = buildPathMappingOrNull(requestPath, targetPath, existingRequests)
    AlertDialog(
        onDismissRequest = { done(null) },
        title = { AppText("添加路径映射") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                AppText("常用请求目录", style = MaterialTheme.typography.titleSmall)
                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    for (preset in listOf("Download", "Pictures", "DCIM", "Documents", "Music", "Movies")) {
                        FilterChip(requestPath == preset, { requestPath = preset }, label = { AppText(preset) })
                    }
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedButton(onClick = { pickingRequestPublic = true }, enabled = state.connected, modifier = Modifier.weight(1f)) {
                        AppText(if (requestPath.isEmpty()) "从公共目录选择" else "请求：$requestPath")
                    }
                    if (app != null) {
                        OutlinedButton(onClick = { pickingRequestIsolated = true }, enabled = state.connected, modifier = Modifier.weight(1f)) {
                            AppText("从隔离目录选择")
                        }
                    }
                }
                OutlinedButton(onClick = { pickingTarget = true }, enabled = state.connected, modifier = Modifier.fillMaxWidth()) {
                    AppText(if (targetPath.isEmpty()) "选择目标公共目录" else "目标：$targetPath")
                }
                if (requestPath.isNotEmpty() && targetPath.isNotEmpty() && preview.isFailure) {
                    AppText(preview.exceptionOrNull()?.message ?: "映射无效", color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
                }
            }
        },
        confirmButton = {
            Button(onClick = { preview.getOrNull()?.let(done) }, enabled = preview.isSuccess) { AppText("添加") }
        },
        dismissButton = { TextButton(onClick = { done(null) }) { AppText("取消") } },
    )
    if (pickingRequestPublic) {
        DirectoryPicker(state, userId = userId, title = "选择请求目录") { value ->
            value?.singleOrNull()?.let { requestPath = it }
            pickingRequestPublic = false
        }
    }
    if (pickingRequestIsolated && app != null) {
        DirectoryPicker(state, app = app, title = "选择请求目录") { value ->
            value?.singleOrNull()?.let { requestPath = it }
            pickingRequestIsolated = false
        }
    }
    if (pickingTarget) {
        DirectoryPicker(state, userId = userId, title = "选择目标公共目录") { value ->
            value?.singleOrNull()?.let { targetPath = it }
            pickingTarget = false
        }
    }
}

@Composable
internal fun ToggleLine(title: String, checked: Boolean, change: (Boolean) -> Unit) {
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
        AppText(title, Modifier.weight(1f)); Switch(checked, change)
    }
}

@Composable
internal fun ShareEditor(state: ManagerState, userId: Int, consumerPackage: String = "", done: (SharedFolder?) -> Unit) {
    var owner by remember { mutableStateOf("") }
    var source by remember { mutableStateOf("") }
    var target by remember { mutableStateOf("") }
    var readOnly by remember { mutableStateOf(true) }
    var error by remember { mutableStateOf("") }
    var pickingSource by remember { mutableStateOf(false) }
    var pickingTarget by remember { mutableStateOf(false) }
    var manual by remember { mutableStateOf(false) }
    val sourceApps = (if (userId == state.userId) state.apps else state.otherUserApps).filter { it.uid / 100000 == userId && it.uid % 100000 in 10000..19999 && it.packageName != consumerPackage }
    val ownerApp = sourceApps.firstOrNull { it.packageName == owner }
    EditorPage(
        "共享另一个应用的文件夹",
        { done(null) },
        save = {
            if (!owner.matches(Regex("[A-Za-z_][A-Za-z0-9_]*(\\.[A-Za-z_][A-Za-z0-9_]*)+")) || !ManagerValidation.relative(source.trim()) || !ManagerValidation.relative(target.trim())) error = "请选择来源应用和文件夹"
            else done(SharedFolder.newBuilder().setOwnerPackage(owner.trim()).setSourceDir(source.trim()).setTargetDir(target.trim()).setReadOnly(readOnly).build())
        },
        enabled = state.connected && !state.busy && ownerApp != null && source.isNotBlank(),
        confirmLabel = "添加",
    ) {
        SectionCard {
            AppPicker(sourceApps, ownerApp) {
                if (owner != it.packageName) { if (target == source) target = ""; source = "" }
                owner = it.packageName
            }
            OutlinedButton(onClick = { pickingSource = true }, enabled = state.connected && ownerApp != null, modifier = Modifier.fillMaxWidth()) { AppText(source.ifEmpty { "选择来源文件夹" }) }
            AppText("显示为：${target.ifEmpty { "与来源文件夹相同" }}", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                TextButton(onClick = { pickingTarget = true }, enabled = state.connected) { AppText("更改显示位置") }
                TextButton(onClick = { manual = !manual }) { AppText(if (manual) "收起手动编辑" else "手动编辑路径") }
            }
            if (manual) {
                OutlinedTextField(source, { source = it }, Modifier.fillMaxWidth(), label = { AppText("来源文件夹") })
                OutlinedTextField(target, { target = it }, Modifier.fillMaxWidth(), label = { AppText("显示位置") })
            }
            ToggleLine("只读", readOnly) { readOnly = it }
            AppText("需要来源应用已经建立隔离空间。共享会授予此目录的访问权限，请确认目录内容。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            if (error.isNotEmpty()) AppText(error, color = MaterialTheme.colorScheme.error)
        }
    }
    if (pickingSource && ownerApp != null) DirectoryPicker(state, ownerApp) { value ->
        value?.singleOrNull()?.let { if (target.isEmpty() || target == source) target = it; source = it }
        pickingSource = false
    }
    if (pickingTarget) DirectoryPicker(state, userId = userId) { value -> value?.singleOrNull()?.let { target = it }; pickingTarget = false }
}

@Composable
internal fun AppPolicyEditor(state: ManagerState, app: ManagedApp, close: () -> Unit) {
    val draft = remember(app.packageName) { PolicyDraft(state.policyFor(app)) }
    var enabled by remember { mutableStateOf(state.ruleFor(app)?.let { !it.disabled } ?: false) }
    var error by remember { mutableStateOf("") }
    val userApps = if (app.uid / 100000 == state.userId) state.apps else state.otherUserApps
    val shared = sharedUidMembers(userApps, app).filter { it.packageName != app.packageName }
    EditorPage(
        "共享与高级规则",
        close,
        save = {
            runCatching { draft.build(app.packageName, app.uid / 100000, state.local.folderTemplatesList) }
                .onSuccess { state.savePolicy(app, enabled, it); close() }.onFailure { error = it.message ?: "规则无效" }
        },
        enabled = state.connected && !state.busy,
    ) {
        SectionCard {
            ToggleLine("启用存储隔离", enabled) { enabled = it }
            if (shared.isNotEmpty()) {
                Info("共享 UID 应用会同步此规则：${shared.joinToString { it.packageName }}", true)
            }
        }
        PolicyFields(state, draft, app)
        if (error.isNotEmpty()) AppText(error, color = MaterialTheme.colorScheme.error)
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun RuleLibraryScreen(state: ManagerState) {
    var templateEditor by remember { mutableStateOf<FolderTemplate?>(null) }
    var entryEditor by remember { mutableStateOf<LocalAppRule?>(null) }
    var deletingTemplate by remember { mutableStateOf<FolderTemplate?>(null) }
    var deletingRule by remember { mutableStateOf<LocalAppRule?>(null) }
    var applying by remember { mutableStateOf<LocalAppRule?>(null) }
    var importing by remember { mutableStateOf<ManagerBackup?>(null) }
    var replace by remember { mutableStateOf(false) }
    var query by rememberSaveable { mutableStateOf("") }
    var templatesOnly by rememberSaveable { mutableStateOf(true) }
    var backupOptions by remember { mutableStateOf(false) }
    val create = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) { if (it != null) state.exportLibrary(it) }
    val open = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
        if (uri != null) state.task { importing = readRuleLibrary(state.context, uri) }
    }
    Page {
        item {
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically) {
                FilterChip(templatesOnly, { templatesOnly = true }, label = { AppText("目录模板") })
                FilterChip(!templatesOnly, { templatesOnly = false }, label = { AppText("本地规则") })
                Spacer(Modifier.weight(1f))
                TextButton(onClick = { backupOptions = !backupOptions }) { AppText(if (backupOptions) "收起备份" else "导入/导出") }
            }
        }
        if (backupOptions) item {
            SectionCard {
                Heading("本地规则库", "规则与目录模板保存在设备，可备份到你选择的文件")
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                    OutlinedButton(onClick = { create.launch("存储隔离-本地规则.sisolation") }, modifier = Modifier.weight(1f)) { AppText("导出规则库") }
                    OutlinedButton(onClick = { open.launch(arrayOf("*/*")) }, modifier = Modifier.weight(1f)) { AppText("导入规则库") }
                }
                AppText("本地审阅标记代表你自己的判断；导入的规则需要手动应用到应用。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
        if (templatesOnly) item {
            Row(Modifier.fillMaxWidth().padding(horizontal = 4.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                Column(Modifier.weight(1f)) { Heading("目录模板", "${state.local.folderTemplatesCount} 个") }
                OutlinedButton(
                    onClick = { state.installStandardTemplates() },
                    enabled = !state.busy,
                    shape = RoundedCornerShape(999.dp),
                    contentPadding = PaddingValues(horizontal = 12.dp, vertical = 6.dp),
                ) {
                    AppText("标准模板")
                }
                Button(
                    onClick = { templateEditor = FolderTemplate.newBuilder().setId(UUID.randomUUID().toString()).build() },
                    shape = RoundedCornerShape(999.dp),
                    contentPadding = PaddingValues(horizontal = 14.dp, vertical = 6.dp),
                ) {
                    Glyph("add", null, Modifier.size(16.dp), MaterialTheme.colorScheme.onPrimary)
                    Spacer(Modifier.width(4.dp))
                    AppText("新建模板")
                }
            }
        }
        if (templatesOnly && state.local.folderTemplatesCount == 0) {
            item { EmptyState("还没有目录模板", "创建常用目录组合（如相册或下载），可在应用和自动配置中一键套用。", icon = "template") }
        }
        if (templatesOnly) items(state.local.folderTemplatesList, key = { "template-${it.id}" }) { template ->
            SectionCard {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    IconBadge("template", size = 36.dp, iconSize = 18.dp)
                    AppText(template.title, Modifier.weight(1f), style = MaterialTheme.typography.titleMedium)
                    TextButton(onClick = { templateEditor = template }) { AppText("编辑") }
                    TextButton(onClick = { deletingTemplate = template }) { AppText("删除") }
                }
                if (template.whitelistDirsCount == 0) {
                    AppText("不开放公共目录", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                } else {
                    FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        for (dir in template.whitelistDirsList) StatusPill(dir, if (dir.startsWith("!")) PillTone.DANGER else PillTone.SUCCESS)
                    }
                }
            }
        }
        if (!templatesOnly) item {
            Row(Modifier.fillMaxWidth().padding(horizontal = 4.dp), verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) { Heading("应用规则", "${state.local.localRulesCount} 个") }
                Button(
                    onClick = {
                        entryEditor = LocalAppRule.newBuilder()
                            .setPolicy(
                                IsolationPolicy.newBuilder()
                                    .setStorageLocation(StorageLocation.STORAGE_LOCATION_EXTERNAL_DATA)
                                    .setProvider(defaultProviderPolicy()),
                            )
                            .build()
                    },
                    shape = RoundedCornerShape(999.dp),
                    contentPadding = PaddingValues(horizontal = 14.dp, vertical = 6.dp),
                ) {
                    Glyph("add", null, Modifier.size(16.dp), MaterialTheme.colorScheme.onPrimary)
                    Spacer(Modifier.width(4.dp))
                    AppText("新建规则")
                }
            }
        }
        if (!templatesOnly) item {
            OutlinedTextField(query, { query = it }, Modifier.fillMaxWidth(), singleLine = true, placeholder = { AppText("搜索规则名称、包名或说明") }, leadingIcon = { Glyph("search", null) }, shape = RoundedCornerShape(28.dp))
        }
        if (!templatesOnly) items(state.local.localRulesList.filter { it.title.contains(query, true) || it.packageName.contains(query, true) || it.note.contains(query, true) }, key = { "rule-${it.packageName}" }) { entry ->
            SectionCard {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                    Heading(entry.title.ifEmpty { entry.packageName }, entry.packageName)
                    if (entry.trusted) StatusPill("本地已审阅", PillTone.SUCCESS)
                }
                if (entry.note.isNotEmpty()) AppText(entry.note, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                AppText("${entry.policy.templateIdsCount} 个模板 · ${entry.policy.sharedFoldersCount} 个共享目录 · ${entry.exportsCount} 条导出规则", style = MaterialTheme.typography.bodySmall)
                Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                    TextButton(onClick = { applying = entry }, enabled = state.connected && state.apps.any { it.packageName == entry.packageName && it.uid % 100000 in 10000..19999 }) { AppText("应用到当前用户") }
                    TextButton(onClick = { entryEditor = entry }) { AppText("编辑") }
                    TextButton(onClick = { deletingRule = entry }) { AppText("删除") }
                }
            }
        }
        if (!templatesOnly && state.local.localRulesCount == 0) item { EmptyState("还没有本地应用规则", "可在应用详情中保存当前配置，也可以在这里提前创建规则。", icon = "rule") }
    }
    templateEditor?.let { value -> TemplateEditor(state, value) { templateEditor = null } }
    entryEditor?.let { value -> LocalRuleEditor(state, value) { entryEditor = null } }
    deletingTemplate?.let { value ->
        AlertDialog(
            onDismissRequest = { deletingTemplate = null },
            title = { AppText("删除模板？") },
            text = {
                AppText(
                    if (state.connected) "会移除关联规则中的模板目录，不删除文件。若这是新应用的最后一个预选模板，自动配置会停用。"
                    else "会从本地规则库删除此模板。已应用的规则会保留原有目录快照。",
                )
            },
            confirmButton = { TextButton(onClick = { state.deleteTemplate(value); deletingTemplate = null }, enabled = !state.busy) { AppText("删除") } },
            dismissButton = { TextButton(onClick = { deletingTemplate = null }) { AppText("取消") } },
        )
    }
    deletingRule?.let { value ->
        AlertDialog(
            onDismissRequest = { deletingRule = null },
            title = { AppText("删除本地规则？") },
            text = { AppText("只删除规则库条目，已配置应用和文件保持不变。") },
            confirmButton = { TextButton(onClick = { state.deleteLocalRule(value); deletingRule = null }) { AppText("删除") } },
            dismissButton = { TextButton(onClick = { deletingRule = null }) { AppText("取消") } },
        )
    }
    applying?.let { value ->
        AlertDialog(
            onDismissRequest = { applying = null },
            title = { AppText("应用这条本地规则？") },
            text = { AppText("将替换当前用户的 ${value.packageName} 隔离设置及导出规则，启用自动隔离。不会移动旧文件；请重新启动目标应用。") },
            confirmButton = { Button(onClick = { state.apps.firstOrNull { it.packageName == value.packageName }?.let { state.applyLocalRule(value, it) }; applying = null }, enabled = !state.busy) { AppText("应用") } },
            dismissButton = { TextButton(onClick = { applying = null }) { AppText("取消") } },
        )
    }
    importing?.let { value ->
        AlertDialog(
            onDismissRequest = { importing = null },
            title = { AppText("导入本地规则库？") },
            text = {
                Column {
                    AppText("${value.folderTemplatesCount} 个目录模板，${value.localRulesCount} 个应用规则。同包名或模板 ID 的内容会更新。")
                    ToggleLine("替换整个本地规则库", replace) { replace = it }
                    AppText("连接服务后，同 ID 的模板会同步。离线移除的模板在已配置应用中保留原有目录快照。应用规则需手动应用。", style = MaterialTheme.typography.bodySmall)
                }
            },
            confirmButton = { Button(onClick = { state.importLibrary(value, replace); importing = null }, enabled = !state.busy) { AppText("导入") } },
            dismissButton = { TextButton(onClick = { importing = null }) { AppText("取消") } },
        )
    }
}

@Composable
internal fun TemplateEditor(state: ManagerState, template: FolderTemplate, close: () -> Unit) {
    var title by remember { mutableStateOf(template.title) }
    var dirs by remember { mutableStateOf(template.whitelistDirsList.joinToString("\n")) }
    var error by remember { mutableStateOf("") }
    var pickingDirectory by remember { mutableStateOf(false) }
    var manual by remember { mutableStateOf(false) }
    EditorPage(
        "目录模板",
        close,
        save = {
            runCatching {
                require(title.isNotBlank() && title.length <= 128) { "请填写模板名称，最多128字" }
                template.toBuilder().setTitle(title.trim()).clearWhitelistDirs().addAllWhitelistDirs(ManagerValidation.whitelist(dirs)).build()
            }.onSuccess { state.saveTemplate(it); close() }.onFailure { error = it.message ?: "模板无效" }
        },
        enabled = !state.busy,
    ) {
        SectionCard {
            OutlinedTextField(title, { title = it }, Modifier.fillMaxWidth(), label = { AppText("模板名称") })
            AppText(dirs.lines().filter(String::isNotBlank).joinToString("、").ifEmpty { "尚未选择文件夹" }, style = MaterialTheme.typography.bodyMedium)
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedButton(onClick = { pickingDirectory = true }, enabled = state.connected) { AppText("选择文件夹") }
                TextButton(onClick = { manual = !manual }) { AppText(if (manual) "收起手动编辑" else "手动编辑路径") }
            }
            if (manual) OutlinedTextField(dirs, { dirs = it }, Modifier.fillMaxWidth(), minLines = 2, label = { AppText("目录路径，每行一个") })
            if (error.isNotEmpty()) AppText(error, color = MaterialTheme.colorScheme.error)
        }
    }
    if (pickingDirectory) DirectoryPicker(state, initialSelection = dirs.lines().map(String::trim).filter(String::isNotEmpty)) { value ->
        if (value != null) dirs = value.joinToString("\n")
        pickingDirectory = false
    }
}

@Composable
internal fun LocalRuleEditor(state: ManagerState, entry: LocalAppRule, close: () -> Unit) {
    var packageName by remember { mutableStateOf(entry.packageName) }
    var title by remember { mutableStateOf(entry.title) }
    var note by remember { mutableStateOf(entry.note) }
    var author by remember { mutableStateOf(entry.author) }
    var trusted by remember { mutableStateOf(entry.trusted) }
    var error by remember { mutableStateOf("") }
    val draft = remember { PolicyDraft(entry.policy) }
    val exports = remember { entry.exportsList.toMutableStateList() }
    var addingExport by remember { mutableStateOf(false) }

    EditorPage(
        "本地应用规则",
        close,
        save = {
            runCatching {
                val policy = draft.build(packageName.trim(), 0, state.local.folderTemplatesList)
                entry.toBuilder().setPackageName(packageName.trim()).setTitle(title.trim()).setNote(note).setAuthor(author.trim()).setTrusted(trusted)
                    .setPolicy(policy).clearTemplateIds().addAllTemplateIds(policy.templateIdsList).clearExports().addAllExports(exports)
                    .setUpdatedMs(System.currentTimeMillis()).build().also { LocalRules.validateRule(it, state.local.folderTemplatesList) }
            }.onSuccess { state.saveLocalRule(it); close() }.onFailure { error = it.message ?: "本地规则无效" }
        },
        enabled = !state.busy,
        confirmLabel = "保存到规则库",
    ) {
        SectionCard {
            if (entry.packageName.isEmpty()) AppPicker(state.apps.filter { it.uid % 100000 in 10000..19999 }, state.apps.firstOrNull { it.packageName == packageName }) {
                packageName = it.packageName; if (title.isEmpty()) title = it.name
            }
            OutlinedTextField(packageName, { packageName = it }, Modifier.fillMaxWidth(), label = { AppText("应用包名") }, enabled = entry.packageName.isEmpty())
            OutlinedTextField(title, { title = it }, Modifier.fillMaxWidth(), label = { AppText("规则名称") })
            OutlinedTextField(author, { author = it }, Modifier.fillMaxWidth(), label = { AppText("作者或来源备注，可留空") })
            OutlinedTextField(note, { note = it }, Modifier.fillMaxWidth(), minLines = 2, label = { AppText("说明或观察记录") })
            ToggleLine("我已审阅此本地规则", trusted) { trusted = it }
        }
        PolicyFields(state, draft, state.apps.firstOrNull { it.packageName == packageName.trim() })
        SectionCard {
            Heading("导出规则", "路径均相对应用隔离空间和公共存储，可跨设备恢复")
            for ((index, export) in exports.withIndex()) {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                    AppText("${export.sourceRelative.ifEmpty { "整个隔离空间" }} → ${export.targetRelative}", Modifier.weight(1f))
                    TextButton(onClick = { exports.removeAt(index) }) { AppText("删除") }
                }
            }
            OutlinedButton(onClick = { addingExport = true }, enabled = state.connected && exports.size < 32) { AppText("添加导出规则") }
            if (error.isNotEmpty()) AppText(error, color = MaterialTheme.colorScheme.error)
        }
    }
    if (addingExport) LocalExportEditor(state, packageName.trim()) { value -> if (value != null) exports += value; addingExport = false }
}

@Composable
private fun LocalExportEditor(state: ManagerState, packageName: String, done: (LocalExportRule?) -> Unit) {
    var source by remember { mutableStateOf("") }
    var target by remember { mutableStateOf("") }
    var delete by remember { mutableStateOf(false) }
    var pickingSource by remember { mutableStateOf(false) }
    var pickingTarget by remember { mutableStateOf(false) }
    val targetApp = remember(packageName, state.apps) { state.apps.firstOrNull { it.packageName == packageName } }
    val valid = (source.isEmpty() || ManagerValidation.relative(source.trim())) && ManagerValidation.relative(target.trim())
    AlertDialog(
        onDismissRequest = { done(null) },
        title = { AppText("本地导出规则") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedButton(
                        onClick = { pickingSource = true },
                        enabled = state.connected && targetApp != null,
                        modifier = Modifier.weight(1f),
                    ) { AppText(if (source.isEmpty()) "来源：整个隔离空间" else "来源：$source") }
                    if (source.isNotEmpty()) {
                        TextButton(onClick = { source = "" }) { AppText("重置") }
                    }
                }
                OutlinedButton(
                    onClick = { pickingTarget = true },
                    enabled = state.connected,
                    modifier = Modifier.fillMaxWidth(),
                ) { AppText(if (target.isEmpty()) "选择公共目标目录" else "目标：$target") }
                ToggleLine("源文件删除时同步删除目标副本", delete) { delete = it }
            }
        },
        confirmButton = {
            Button(
                onClick = {
                    done(
                        LocalExportRule.newBuilder().setSourceRelative(source.trim()).setTargetRelative(target.trim())
                            .setBackend(ExportBackend.EXPORT_BACKEND_ATOMIC_COPY).setPropagateDelete(delete).build(),
                    )
                },
                enabled = valid,
            ) { AppText("添加") }
        },
        dismissButton = { TextButton(onClick = { done(null) }) { AppText("取消") } },
    )
    if (pickingSource && targetApp != null) {
        DirectoryPicker(state, app = targetApp, title = "选择来源子目录") { value ->
            value?.singleOrNull()?.let { source = it }
            pickingSource = false
        }
    }
    if (pickingTarget) {
        DirectoryPicker(state, userId = state.userId, title = "选择公共目标目录") { value ->
            value?.singleOrNull()?.let { target = it }
            pickingTarget = false
        }
    }
}
