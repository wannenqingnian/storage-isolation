package com.yg.storageisolation.ui

import android.text.format.Formatter
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Checkbox
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Surface
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.ManagerFileAction
import yg.storage_isolation.v1.ManagerFileMutation
import yg.storage_isolation.v1.ManagerFilePlan
import yg.storage_isolation.v1.ManagerFileRequest
import yg.storage_isolation.v1.ManagerFileTasks
import yg.storage_isolation.v1.ManagerSpace
import yg.storage_isolation.v1.MsgType
import yg.storage_isolation.v1.StorageLocation

fun ManagerState.fileScope(app: ManagedApp?, shared: Boolean, path: String): ManagerFileRequest =
    ManagerFileRequest.newBuilder().setSharedStorage(shared).setUserId(app?.uid?.div(100000) ?: userId)
        .setPackageName(app?.packageName ?: "").setRelativePath(path).also { builder ->
            if (!shared) fileStorageLocation?.let(builder::setStorageLocation)
        }.build()

fun ManagerState.prepareFile(mutation: ManagerFileMutation) = task {
    val result = client.call(MsgType.MSG_MANAGER_FILE_PLAN, mutation) { ManagerFilePlan.parseFrom(it.payload) }
    check(result.ok) { result.error }
    fileMutation = mutation.toBuilder().setPreviewToken(result.previewToken).build()
    filePlan = result
}

fun ManagerState.commitFile() = task {
    val mutation = fileMutation ?: return@task
    val result = client.call(MsgType.MSG_MANAGER_FILE_COMMIT, mutation) { ManagerFilePlan.parseFrom(it.payload) }
    check(result.ok || result.running) { result.error }
    filePlan = null; fileMutation = null; fileClipboard = null
    fileTasks = client.call(MsgType.MSG_MANAGER_FILE_TASKS) { ManagerFileTasks.parseFrom(it.payload) }
    fileRefresh++
    notice = if (result.running) "文件任务已开始，可继续浏览并在任务区查看进度" else "文件操作已完成"
}

fun ManagerState.cancelFile(token: String) = task("已请求取消；已完成的操作会保留结果") {
    client.call(MsgType.MSG_MANAGER_FILE_CANCEL, ManagerFileMutation.newBuilder().setPreviewToken(token).build()) {
        ManagerFilePlan.parseFrom(it.payload)
    }
    fileTasks = client.call(MsgType.MSG_MANAGER_FILE_TASKS) { ManagerFileTasks.parseFrom(it.payload) }
}

fun ManagerState.analyzeFiles(scope: ManagerFileRequest) = task {
    fileSpace = spaceUsage(scope)
}

internal suspend fun ManagerState.spaceUsage(scope: ManagerFileRequest): ManagerSpace =
    client.call(MsgType.MSG_MANAGER_SPACE, scope) { ManagerSpace.parseFrom(it.payload) }

fun ManagerState.prepareStorage(app: ManagedApp) = task("隔离目录已准备，可迁入或新建文件") {
    val result = client.call(
        MsgType.MSG_MANAGER_PREPARE_STORAGE,
        ManagerFileRequest.newBuilder().setUserId(app.uid / 100000).setPackageName(app.packageName).build(),
    ) { ManagerFilePlan.parseFrom(it.payload) }
    check(result.ok) { result.error }
    fileRefresh++
}

private fun actionName(action: ManagerFileAction) = when (action) {
    ManagerFileAction.MANAGER_FILE_ACTION_COPY -> "复制"
    ManagerFileAction.MANAGER_FILE_ACTION_MOVE -> "移动 / 重命名"
    ManagerFileAction.MANAGER_FILE_ACTION_DELETE -> "删除"
    ManagerFileAction.MANAGER_FILE_ACTION_MKDIR -> "新建文件夹"
    else -> "文件操作"
}

@Composable
internal fun FileTools(state: ManagerState, app: ManagedApp?, shared: Boolean, relative: String) {
    var nameDialog by remember { mutableStateOf(false) }
    var name by remember { mutableStateOf("") }
    var migrate by remember { mutableStateOf(false) }
    var locations by remember { mutableStateOf(false) }
    val scope = state.fileScope(app, shared, relative)
    Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
        OutlinedButton({ name = ""; nameDialog = true }, enabled = state.connected && !state.busy, shape = RoundedCornerShape(999.dp)) { AppText("新建目录") }
        OutlinedButton({ state.analyzeFiles(scope) }, enabled = state.connected && !state.busy, shape = RoundedCornerShape(999.dp)) { AppText("空间分析") }
        if (app != null) {
            if (!shared && state.fileError.isNotEmpty() && state.fileStorageLocation == null) {
                Button({ state.prepareStorage(app) }, enabled = state.connected && !state.busy, shape = RoundedCornerShape(999.dp)) { AppText("准备隔离目录") }
            }
            OutlinedButton({ migrate = true }, enabled = state.connected && !state.busy, shape = RoundedCornerShape(999.dp)) { AppText("迁入文件向导") }
            if (!shared) Box {
                TextButton({ locations = true }) { AppText(if (state.fileStorageLocation == null) "当前应用视图" else "查看原存储位置") }
                DropdownMenu(locations, { locations = false }) {
                    DropdownMenuItem({ AppText("当前应用视图") }, { state.fileStorageLocation = null; locations = false })
                    for ((location, label) in storageLocations) DropdownMenuItem({ AppText(label) }, {
                        state.fileStorageLocation = location; locations = false
                    })
                }
            }
        }
    }
    if (state.fileStorageLocation != null && !shared && app != null) {
        Info("正在查看原始目录，便于迁移旧位置的数据。")
    }
    if (nameDialog) AlertDialog(
        onDismissRequest = { nameDialog = false },
        title = { AppText("新建文件夹") },
        text = { OutlinedTextField(name, { name = it }, label = { AppText("文件夹名称") }, singleLine = true) },
        confirmButton = {
            TextButton({
                state.prepareFile(
                    ManagerFileMutation.newBuilder().setAction(ManagerFileAction.MANAGER_FILE_ACTION_MKDIR)
                        .setTarget(scope.toBuilder().setRelativePath(if (relative.isEmpty()) name else "$relative/$name")).build(),
                )
                nameDialog = false
            }, enabled = ManagerValidation.relative(name) && '/' !in name && !state.busy) { AppText("预览") }
        },
        dismissButton = { TextButton({ nameDialog = false }) { AppText("取消") } },
    )
    if (migrate && app != null) MigrationDialog(state, app, if (shared) null else state.fileStorageLocation, relative) { migrate = false }
}

@Composable
internal fun FileClipboardBar(state: ManagerState, app: ManagedApp?, shared: Boolean, relative: String) {
    val clipboard = state.fileClipboard ?: return
    val scope = state.fileScope(app, shared, relative)
    Surface(
        color = MaterialTheme.colorScheme.surfaceContainerHigh,
        tonalElevation = 3.dp,
    ) {
        Column(Modifier.fillMaxWidth()) {
            HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
            Row(
                modifier = Modifier.fillMaxWidth().padding(horizontal = 16.dp, vertical = 10.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(10.dp),
            ) {
                Column(Modifier.weight(1f)) {
                    AppText("待${actionName(clipboard.action)}", style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.primary)
                    AppText(clipboard.source.relativePath, style = MaterialTheme.typography.bodySmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                }
                TextButton({ state.fileClipboard = null }) { AppText("取消") }
                Button(
                    onClick = {
                        val child = clipboard.source.relativePath.substringAfterLast('/')
                        state.prepareFile(clipboard.toBuilder().setTarget(scope.toBuilder().setRelativePath(if (relative.isEmpty()) child else "$relative/$child")).build())
                    },
                    enabled = !state.busy && state.connected,
                    shape = RoundedCornerShape(999.dp),
                ) { AppText("粘贴到此目录") }
            }
        }
    }
}

internal val storageLocations = listOf(
    StorageLocation.STORAGE_LOCATION_EXTERNAL_DATA to "Android/data 目录",
    StorageLocation.STORAGE_LOCATION_MANAGED to "模块管理目录",
    StorageLocation.STORAGE_LOCATION_APP_DATA to "应用数据目录",
    StorageLocation.STORAGE_LOCATION_APP_CACHE to "应用缓存目录",
)

@Composable
internal fun FileEntryActions(state: ManagerState, scope: ManagerFileRequest) {
    var expanded by remember { mutableStateOf(false) }
    var rename by remember { mutableStateOf(false) }
    var exporting by remember { mutableStateOf(false) }
    var name by remember { mutableStateOf("") }
    Box {
        TextButton({ expanded = true }, enabled = !state.busy) { AppText("操作") }
        DropdownMenu(expanded, { expanded = false }) {
            if (!scope.sharedStorage && scope.packageName.isNotEmpty()) {
                DropdownMenuItem({ AppText("导出到公共目录") }, {
                    exporting = true; expanded = false
                })
            }
            for (action in listOf(ManagerFileAction.MANAGER_FILE_ACTION_COPY, ManagerFileAction.MANAGER_FILE_ACTION_MOVE)) {
                DropdownMenuItem({ AppText(actionName(action)) }, {
                    state.fileClipboard = ManagerFileMutation.newBuilder().setAction(action).setSource(scope).build(); expanded = false
                })
            }
            DropdownMenuItem({ AppText("重命名") }, { name = scope.relativePath.substringAfterLast('/'); rename = true; expanded = false })
            DropdownMenuItem({ AppText("删除") }, {
                state.prepareFile(ManagerFileMutation.newBuilder().setAction(ManagerFileAction.MANAGER_FILE_ACTION_DELETE).setSource(scope).build()); expanded = false
            })
        }
    }
    if (exporting && !scope.sharedStorage && scope.packageName.isNotEmpty()) {
        DirectoryPicker(state, app = null, userId = scope.userId, title = "选择导出目标目录") { picked ->
            exporting = false
            val dir = picked?.firstOrNull().orEmpty()
            if (dir.isNotEmpty()) {
                val child = scope.relativePath.substringAfterLast('/')
                state.prepareFile(
                    ManagerFileMutation.newBuilder()
                        .setAction(ManagerFileAction.MANAGER_FILE_ACTION_COPY)
                        .setSource(scope)
                        .setTarget(
                            ManagerFileRequest.newBuilder()
                                .setSharedStorage(true)
                                .setUserId(scope.userId)
                                .setRelativePath("$dir/$child")
                                .build(),
                        )
                        .build(),
                )
            }
        }
    }
    if (rename) AlertDialog(
        onDismissRequest = { rename = false },
        title = { AppText("重命名") },
        text = { OutlinedTextField(name, { name = it }, label = { AppText("新名称") }, singleLine = true) },
        confirmButton = {
            TextButton({
                val parent = scope.relativePath.substringBeforeLast('/', "")
                state.prepareFile(
                    ManagerFileMutation.newBuilder().setAction(ManagerFileAction.MANAGER_FILE_ACTION_MOVE).setSource(scope)
                        .setTarget(scope.toBuilder().setRelativePath(if (parent.isEmpty()) name else "$parent/$name")).build(),
                )
                rename = false
            }, enabled = ManagerValidation.relative(name) && '/' !in name && name != scope.relativePath.substringAfterLast('/') && !state.busy) { AppText("预览") }
        },
        dismissButton = { TextButton({ rename = false }) { AppText("取消") } },
    )
}

@Composable
private fun MigrationDialog(state: ManagerState, app: ManagedApp, viewedLocation: StorageLocation?, relative: String, close: () -> Unit) {
    val policy = state.policyFor(app)
    val previousLocations = storageLocations.filter { it.first != policy.storageLocation }
    var oldLocation by remember { mutableStateOf(viewedLocation?.takeUnless { it == policy.storageLocation }) }
    var source by remember { mutableStateOf(if (oldLocation == null) "Download" else relative) }
    var target by remember { mutableStateOf(if (oldLocation == null) "Download-imported" else relative.substringAfterLast('/')) }
    var move by remember { mutableStateOf(false) }
    var chooseSource by remember { mutableStateOf(false) }
    val oldRoot = oldLocation?.let { LocalRules.root(policy.toBuilder().setStorageLocation(it).build()) }
    val sourceName = previousLocations.firstOrNull { it.first == oldLocation }?.second ?: "公共存储"
    val plan = runCatching { migrationRequest(policy, oldLocation, source, target, move) }
    AlertDialog(
        onDismissRequest = close,
        title = { AppText("迁入 ${app.name}") },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                AppText("选择要迁入当前隔离空间的文件或目录。目标的上级目录须已建立，目标名称须未使用。")
                Box {
                    OutlinedButton({ chooseSource = true }) { AppText("来源：$sourceName") }
                    DropdownMenu(chooseSource, { chooseSource = false }) {
                        DropdownMenuItem({ AppText("公共存储") }, { oldLocation = null; chooseSource = false })
                        for ((location, label) in previousLocations) {
                            DropdownMenuItem({ AppText(label) }, { oldLocation = location; chooseSource = false })
                        }
                    }
                }
                OutlinedTextField(source, { source = it }, label = { AppText("来源相对路径") }, singleLine = true)
                OutlinedTextField(target, { target = it }, label = { AppText("隔离空间中的目标路径") }, singleLine = true)
                Row(verticalAlignment = Alignment.CenterVertically) { Checkbox(move, { move = it }); AppText("移动：成功复制后删除源文件") }
                PathLabel("来源路径", "${oldRoot ?: "/storage/emulated/${policy.userId}"}/$source")
                PathLabel("目标路径", "${LocalRules.root(policy)}/$target")
                if (source.isNotEmpty() && target.isNotEmpty() && plan.isFailure) {
                    AppText(plan.exceptionOrNull()?.message ?: "路径无效", color = MaterialTheme.colorScheme.error)
                }
            }
        },
        confirmButton = {
            TextButton({ plan.getOrNull()?.let { state.prepareFile(it); close() } }, enabled = plan.isSuccess && !state.busy) { AppText("下一步：预览") }
        },
        dismissButton = { TextButton(close) { AppText("取消") } },
    )
}

internal fun migrationRequest(
    policy: IsolationPolicy,
    oldLocation: StorageLocation?,
    source: String,
    target: String,
    move: Boolean,
): ManagerFileMutation {
    require(ManagerValidation.relative(source) && ManagerValidation.relative(target)) { "请填写有效的相对路径" }
    require(oldLocation != policy.storageLocation) { "请选择不同于当前隔离位置的来源" }
    val mapped = policy.whitelistDirsList + policy.sharedFoldersList.map { it.targetDir }
    require(mapped.none { ManagerValidation.within(it, target) || ManagerValidation.within(target, it) }) {
        "目标与公共目录或共享目录重叠，请选择隔离空间中的其他路径"
    }
    val origin = ManagerFileRequest.newBuilder().setUserId(policy.userId).setRelativePath(source)
    if (oldLocation == null) origin.setSharedStorage(true)
    else origin.setPackageName(policy.packageName).setStorageLocation(oldLocation)
    val destination = ManagerFileRequest.newBuilder().setUserId(policy.userId).setPackageName(policy.packageName)
        .setRelativePath(target).setStorageLocation(policy.storageLocation)
    return ManagerFileMutation.newBuilder()
        .setAction(if (move) ManagerFileAction.MANAGER_FILE_ACTION_MOVE else ManagerFileAction.MANAGER_FILE_ACTION_COPY)
        .setSource(origin).setTarget(destination).build()
}

@Composable
internal fun FileTaskPanel(state: ManagerState) {
    val context = LocalContext.current
    var expanded by remember { mutableStateOf(false) }
    if (state.fileTasks.tasksCount == 0 && state.fileTasks.recoveryMessagesCount == 0) return
    SectionCard {
        Heading("文件任务")
        for (message in state.fileTasks.recoveryMessagesList) Info(message, true)
        val visible = if (expanded) state.fileTasks.tasksList else state.fileTasks.tasksList.filter { it.running }.ifEmpty { state.fileTasks.tasksList.takeLast(1) }
        for (job in visible) {
            AppText(if (job.running) "正在处理 · ${job.processedFiles}/${job.fileCount} 个文件" else if (job.committed) "已完成" else "未完成", style = MaterialTheme.typography.titleSmall)
            AppText(job.targetPath.ifEmpty { job.sourcePath }, style = MaterialTheme.typography.bodySmall)
            if (job.running) {
                LinearProgressIndicator(progress = { if (job.bytes == 0L) 0f else (job.processedBytes.toFloat() / job.bytes).coerceIn(0f, 1f) }, modifier = Modifier.fillMaxWidth())
                AppText("${Formatter.formatShortFileSize(context, job.processedBytes)} / ${Formatter.formatShortFileSize(context, job.bytes)}")
                TextButton({ state.cancelFile(job.previewToken) }, enabled = !state.busy) { AppText("取消任务") }
            }
            if (job.error.isNotEmpty()) Info(job.error, true)
        }
        if (state.fileTasks.tasksCount > 1) TextButton({ expanded = !expanded }) { AppText(if (expanded) "收起任务" else "查看本次服务的 ${state.fileTasks.tasksCount} 个任务") }
    }
}

@Composable
internal fun FileDialogs(state: ManagerState) {
    val context = LocalContext.current
    state.filePlan?.let { plan ->
        AlertDialog(
            onDismissRequest = { state.filePlan = null },
            title = { AppText("确认${actionName(state.fileMutation?.action ?: ManagerFileAction.MANAGER_FILE_ACTION_UNSPECIFIED)}？") },
            text = {
                Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    if (plan.sourcePath.isNotEmpty()) PathLabel("来源", plan.sourcePath)
                    if (plan.targetPath.isNotEmpty()) PathLabel("目标", plan.targetPath)
                    AppText("${plan.fileCount} 个文件 · ${plan.directoryCount} 个文件夹 · ${Formatter.formatShortFileSize(context, plan.bytes)}")
                    AppText(if (state.fileMutation?.action == ManagerFileAction.MANAGER_FILE_ACTION_DELETE) "删除后无法撤销，请确认已备份。" else "不会覆盖已有目标；若内容自预览后发生变化，将停止操作。")
                }
            },
            confirmButton = { TextButton({ state.commitFile() }, enabled = !state.busy) { AppText("确认执行") } },
            dismissButton = { TextButton({ state.filePlan = null }) { AppText("取消") } },
        )
    }
    state.fileSpace?.let { usage ->
        AlertDialog(
            onDismissRequest = { state.fileSpace = null },
            title = { AppText("空间分析") },
            text = {
                Column(Modifier.heightIn(max = 460.dp).verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                    AppText("共 ${Formatter.formatShortFileSize(context, usage.bytes)} · ${usage.files} 个文件 · ${usage.directories} 个文件夹")
                    AppText("所在存储可用 ${Formatter.formatShortFileSize(context, usage.availableBytes)}")
                    if (usage.truncated) Info("目录较大，仅显示本次扫描范围的结果。")
                    for (child in usage.childrenList) {
                        AppText("${child.name} · ${Formatter.formatShortFileSize(context, child.bytes)}")
                        LinearProgressIndicator(progress = { if (usage.bytes == 0L) 0f else (child.bytes.toFloat() / usage.bytes).coerceIn(0f, 1f) }, modifier = Modifier.fillMaxWidth())
                    }
                }
            },
            confirmButton = { TextButton({ state.fileSpace = null }) { AppText("关闭") } },
        )
    }
}
