package com.yg.storageisolation.ui

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Checkbox
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.SmallFloatingActionButton
import androidx.compose.material3.Surface
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import kotlinx.coroutines.launch
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import yg.storage_isolation.v1.MonitorBackend
import yg.storage_isolation.v1.MonitorKind
import yg.storage_isolation.v1.MonitorReadRequest
import yg.storage_isolation.v1.MonitorRecord

// 与原版监视列表一致：仅合并显示，不改动服务保留的原始记录。
// 只合并同进程、同路径、同操作的重复调用，时间跨度在窗口内才合并。
private const val MONITOR_GROUP_WINDOW_MS = 3000L
private val MONITOR_GROUPABLE_OPERATIONS = setOf(
    "open", "openat", "open(create)", "openat(create)", "mkdir", "mkdirat",
    "unlink", "unlinkat", "rename", "renameat", "media_query", "download_query", "external_query",
)

private data class MonitorGroupKey(
    val packageName: String,
    val pid: Int,
    val uid: Int,
    val path: String,
    val targetPath: String,
    val operation: String,
    val resultErrno: Int,
    val succeeded: Boolean,
    val isolated: Boolean,
)

internal data class GroupedMonitorRecord(val record: MonitorRecord, val count: Int, val latestTimestampMs: Long = record.timestampMs)

internal fun monitorSearchMatches(record: MonitorRecord, query: String, appName: String): Boolean {
    val keyword = query.trim()
    return keyword.isEmpty() || listOf(appName, record.packageName, record.command, record.path, record.targetPath, record.resolvedPath)
        .any { it.contains(keyword, ignoreCase = true) }
}

internal fun groupMonitorRecords(records: List<MonitorRecord>): List<GroupedMonitorRecord> {
    if (records.size < 2) return records.map { GroupedMonitorRecord(it, 1) }
    val result = ArrayList<GroupedMonitorRecord>(records.size)
    val indexByKey = HashMap<MonitorGroupKey, Int>()
    for (record in records) {
        val groupable = record.timestampMs > 0 && record.operation in MONITOR_GROUPABLE_OPERATIONS
        if (!groupable) { result.add(GroupedMonitorRecord(record, 1)); continue }
        val key = MonitorGroupKey(
            record.packageName, record.pid, record.uid, record.path, record.targetPath,
            record.operation, record.resultErrno, record.operationSucceeded, record.isolated,
        )
        val previousIndex = indexByKey[key]
        val previous = previousIndex?.let(result::getOrNull)
        if (previous != null &&
            previous.record.timestampMs >= record.timestampMs &&
            previous.latestTimestampMs - record.timestampMs <= MONITOR_GROUP_WINDOW_MS) {
            result[previousIndex] = previous.copy(
                record = previous.record.toBuilder()
                    .setSequence(minOf(previous.record.sequence, record.sequence))
                    .setTimestampMs(record.timestampMs)
                    .build(),
                count = previous.count + 1,
            )
        } else {
            indexByKey[key] = result.size
            result.add(GroupedMonitorRecord(record, 1))
        }
    }
    return result
}

private fun compactMonitorPath(path: String): Pair<String, String> {
    if (path.isEmpty()) return "" to ""
    val stripped = path.replace(Regex("^/storage/emulated/\\d+/"), "")
    val slash = stripped.lastIndexOf('/')
    return if (slash >= 0) stripped.substring(slash + 1) to stripped.substring(0, slash)
    else stripped to ""
}

internal fun extractPublicRelativeFolder(path: String, isDirectory: Boolean): String? {
    val match = Regex("^/storage/emulated/\\d+/(.+)$").matchEntire(path.trim()) ?: return null
    val relative = match.groupValues[1].trim('/')
    if (relative.isEmpty()) return null
    val folder = if (isDirectory) relative else {
        val slash = relative.lastIndexOf('/')
        if (slash <= 0) return null
        relative.substring(0, slash)
    }
    return runCatching { ManagerValidation.whitelist(folder).singleOrNull() }.getOrNull()
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
internal fun MonitorScreen(
    state: ManagerState,
    openApp: (ManagedApp) -> Unit = { state.monitorAppDetails(it) },
) {
    var settings by remember { mutableStateOf(false) }
    var more by remember { mutableStateOf(false) }
    var help by remember { mutableStateOf(false) }
    var filtering by remember { mutableStateOf(false) }
    var clearing by remember { mutableStateOf(false) }
    var selected by remember { mutableStateOf<MonitorRecord?>(null) }
    var historyOnly by remember { mutableStateOf(false) }
    var quickFilter by rememberSaveable { mutableStateOf(0) } // 0=all, 1=app calls, 2=failed, 3=isolated
    var quickFilterMenu by remember { mutableStateOf(false) }
    var searchExpanded by rememberSaveable { mutableStateOf(false) }
    val unavailable = monitorUnavailableReason(state.connected, state.rules.moduleInstalled, state.rules.moduleDisabled)
    if (unavailable != null && !historyOnly) {
        Page {
            item {
                EmptyState(
                    title = "监视不可用",
                    body = "$unavailable。应用操作监视需要配套模块，服务单独产生的目录变化不能代替应用操作记录。",
                    icon = "monitor",
                ) {
                    Column(horizontalAlignment = Alignment.CenterHorizontally, verticalArrangement = Arrangement.spacedBy(8.dp)) {
                        Button(onClick = { if (state.connected) state.refresh() else state.connect() }, enabled = !state.busy) {
                            AppText(if (state.connected) "重新检测" else "连接并检测")
                        }
                        if (state.logs.isNotEmpty()) TextButton(onClick = { historyOnly = true }) { AppText("仅查看历史记录") }
                        if (state.connected && state.monitor.metrics.running) TextButton(onClick = { state.stopMonitor() }, enabled = !state.busy) { AppText("停止现有目录采集") }
                    }
                }
            }
        }
        return
    }
    val context = LocalContext.current
    val filter = state.local.monitorFilter
    var search by rememberSaveable { mutableStateOf("") }
    val appByKey = remember(state.apps) {
        state.apps.associateBy { it.packageName to it.uid }
    }
    val visibleRecords = state.logs.filter { record ->
        val matchesSearch = monitorSearchMatches(
            record,
            search,
            appByKey[record.packageName to record.uid]?.name.orEmpty(),
        )
        val matchesQuick = when (quickFilter) {
            1 -> record.operation.isNotEmpty()
            2 -> record.operation.isNotEmpty() && !record.operationSucceeded
            3 -> record.isolated
            else -> true
        }
        matchesSearch && matchesQuick
    }
    LaunchedEffect(search, state.historyMore) {
        if (search.isNotBlank() && state.historyMore && !state.busy) {
            state.loadAllMonitorHistory()
        }
    }
    LaunchedEffect(visibleRecords) {
        state.ensureIconsForPackages(visibleRecords.map { it.packageName })
    }
    val listState = rememberLazyListState()
    val coroutineScope = rememberCoroutineScope()
    val showScrollTop by remember { derivedStateOf { listState.firstVisibleItemIndex > 2 } }
    val export = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("text/plain")) {
        if (it != null) state.exportMonitorRecords(it, visibleRecords)
    }
    val hasServerFilter = filter.packageMode != 0 || filter.pathKeyword.isNotEmpty() || filter.excludeOwnFiles || filter.resultFilter != 0 || filter.kindsCount > 0

    Box(Modifier.fillMaxSize()) {
    Page(listState = listState) {
        if (unavailable == null) item {
            val running = state.monitor.metrics.running
            SectionCard(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp)) {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    IconBadge(
                        "monitor",
                        tint = if (running) LocalStatusPalette.current.onSuccessContainer else MaterialTheme.colorScheme.onSurfaceVariant,
                        containerColor = if (running) LocalStatusPalette.current.successContainer else MaterialTheme.colorScheme.surfaceContainerHigh,
                        size = 32.dp,
                        iconSize = 17.dp,
                    )
                    Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(1.dp)) {
                        AppText(
                            if (running) "监视中 · ${state.monitor.metrics.retainedRecords} 条" else "监视已停止",
                            style = MaterialTheme.typography.titleSmall,
                            fontWeight = FontWeight.SemiBold,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                        AppText(
                            if (running) {
                                if (state.monitor.metrics.backend == MonitorBackend.MONITOR_BACKEND_AUTO) {
                                    if (state.monitor.metrics.activeWatches > 0) {
                                        "应用调用 + ${state.monitor.metrics.activeWatches} 个目录监听"
                                    } else {
                                        "应用调用监视"
                                    }
                                } else {
                                    "${state.monitor.metrics.activeWatches} 个监听目录"
                                }
                            } else "点击右侧开始记录",
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    Button(
                        onClick = { if (running) state.stopMonitor() else state.startDefaultMonitor() },
                        enabled = !state.busy,
                        shape = RoundedCornerShape(999.dp),
                        contentPadding = PaddingValues(horizontal = 12.dp, vertical = 4.dp),
                    ) {
                        AppText(if (running) "停止" else "开始", style = MaterialTheme.typography.labelMedium)
                    }
                }
            }
        }
        item {
            Row(
                Modifier.fillMaxWidth().padding(horizontal = 2.dp),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                AppText(
                    "${visibleRecords.size}/${state.logs.size} 条",
                    modifier = Modifier.weight(1f),
                    style = MaterialTheme.typography.labelMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
                Box {
                    val quickLabel = when (quickFilter) {
                        1 -> "应用调用 ▾"
                        2 -> "失败 ▾"
                        3 -> "隔离 ▾"
                        else -> "类型 ▾"
                    }
                    FilterChip(
                        selected = quickFilter != 0,
                        onClick = { quickFilterMenu = true },
                        label = { AppText(quickLabel) },
                    )
                    DropdownMenu(expanded = quickFilterMenu, onDismissRequest = { quickFilterMenu = false }) {
                        DropdownMenuItem(text = { AppText("全部" + if (quickFilter == 0) " ✓" else "") }, onClick = { quickFilter = 0; quickFilterMenu = false })
                        DropdownMenuItem(text = { AppText("仅应用调用" + if (quickFilter == 1) " ✓" else "") }, onClick = { quickFilter = 1; quickFilterMenu = false })
                        DropdownMenuItem(text = { AppText("失败/拒绝" + if (quickFilter == 2) " ✓" else "") }, onClick = { quickFilter = 2; quickFilterMenu = false })
                        DropdownMenuItem(text = { AppText("隔离空间" + if (quickFilter == 3) " ✓" else "") }, onClick = { quickFilter = 3; quickFilterMenu = false })
                    }
                }
                FilterChip(
                    selected = hasServerFilter,
                    onClick = { filtering = true },
                    label = { AppText(if (hasServerFilter) "筛选 ●" else "筛选") },
                )
                IconButton(
                    onClick = {
                        if (searchExpanded && search.isEmpty()) {
                            searchExpanded = false
                        } else {
                            searchExpanded = !searchExpanded
                        }
                    },
                    modifier = Modifier.size(36.dp),
                ) {
                    Glyph(
                        "search",
                        "搜索",
                        tint = if (searchExpanded || search.isNotEmpty()) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                IconButton(
                    onClick = { state.monitorHistory() },
                    enabled = state.connected && !state.busy,
                    modifier = Modifier.size(36.dp),
                ) { Glyph("refresh", "刷新记录") }
                Box {
                    IconButton(onClick = { more = true }, modifier = Modifier.size(36.dp)) { Glyph("more", "更多操作") }
                    DropdownMenu(expanded = more, onDismissRequest = { more = false }) {
                        DropdownMenuItem(text = { AppText("监视设置") }, onClick = { more = false; settings = true }, enabled = unavailable == null)
                        DropdownMenuItem(text = { AppText("导出当前记录") }, onClick = { more = false; export.launch("存储隔离-监视记录.txt") }, enabled = visibleRecords.isNotEmpty() && !state.busy)
                        DropdownMenuItem(text = { AppText("清除记录") }, onClick = { more = false; clearing = true }, enabled = state.connected && !state.busy)
                        DropdownMenuItem(text = { AppText("记录说明") }, onClick = { more = false; help = true })
                    }
                }
            }
        }
        if (searchExpanded || search.isNotEmpty()) {
            item {
                OutlinedTextField(
                    value = search,
                    onValueChange = { search = it },
                    modifier = Modifier.fillMaxWidth(),
                    singleLine = true,
                    placeholder = { AppText("搜索应用、包名或路径") },
                    leadingIcon = { Glyph("search", null) },
                    trailingIcon = {
                        IconButton(onClick = { search = ""; searchExpanded = false }) { Glyph("close", "关闭搜索") }
                    },
                    shape = RoundedCornerShape(24.dp),
                )
            }
        }
        if (unavailable != null) item { Info("仅查看历史：$unavailable") }
        if (hasServerFilter) item {
            val summaryParts = buildList {
                if (filter.packageMode == 1) add("白名单 ${filter.packagesCount} 个应用")
                if (filter.packageMode == 2) add("黑名单 ${filter.packagesCount} 个应用")
                if (filter.pathKeyword.isNotBlank()) add("路径含「${filter.pathKeyword}」")
                if (filter.excludeOwnFiles) add("排除私有目录")
                when (filter.resultFilter) {
                    1 -> add("仅成功")
                    2 -> add("仅失败")
                    3 -> add("仅隔离空间")
                    4 -> add("仅文件变化")
                }
                if (filter.kindsCount > 0) add("已选 ${filter.kindsCount} 种操作")
            }
            SectionCard(
                containerColor = MaterialTheme.colorScheme.secondaryContainer.copy(alpha = 0.42f),
                contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp),
            ) {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                        AppText("已启用高级筛选", style = MaterialTheme.typography.labelLarge, fontWeight = FontWeight.SemiBold)
                        if (summaryParts.isNotEmpty()) {
                            AppText(
                                summaryParts.joinToString(" · "),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                maxLines = 2,
                                overflow = TextOverflow.Ellipsis,
                            )
                        }
                    }
                    TextButton(
                        onClick = { filtering = true },
                        contentPadding = PaddingValues(horizontal = 8.dp, vertical = 0.dp),
                    ) { AppText("修改") }
                    TextButton(
                        onClick = { state.monitorFilter(MonitorReadRequest.getDefaultInstance()) },
                        enabled = state.connected && !state.busy,
                        contentPadding = PaddingValues(horizontal = 8.dp, vertical = 0.dp),
                    ) { AppText("清除") }
                }
            }
        }
        if (state.monitor.metrics.lastError.isNotEmpty()) item { Info(state.monitor.metrics.lastError, true) }
        if (state.logGap) item { Info("部分历史已超出保留范围。", true) }
        if (!state.connected) item { Info("请先在概览页连接服务。") }
        if (visibleRecords.isEmpty()) item { EmptyState("暂无匹配记录", "可清除搜索、调整筛选，或加载更早记录。", icon = "monitor") }
        items(groupMonitorRecords(visibleRecords), key = { it.record.sequence }) { grouped ->
            val record = grouped.record
            val app = appByKey[record.packageName to record.uid]
            val appIcon = state.appIcons[record.packageName] ?: app?.icon
            val resultTone = when {
                record.operation.isEmpty() -> PillTone.NEUTRAL
                record.operationSucceeded -> if (record.isolated) PillTone.INFO else PillTone.SUCCESS
                else -> PillTone.DANGER
            }
            val (leaf, parentDir) = compactMonitorPath(record.path.ifEmpty { kindLabel(record.kind) })
            SectionCard(
                onClick = { selected = record },
                contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp),
            ) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    if (appIcon != null) {
                        Image(appIcon, null, Modifier.size(28.dp).clip(RoundedCornerShape(8.dp)))
                    } else {
                        IconBadge(
                            if (record.operation.isEmpty()) "monitor" else "apps",
                            tint = MaterialTheme.colorScheme.onSurfaceVariant,
                            containerColor = MaterialTheme.colorScheme.surfaceContainerHigh,
                            size = 28.dp,
                            iconSize = 16.dp,
                        )
                    }
                    Column(Modifier.weight(1f)) {
                        val displayTitle = app?.name ?: record.packageName.ifEmpty {
                            record.command.ifEmpty {
                                when (record.kind) {
                                    MonitorKind.MONITOR_COVERAGE_GAP,
                                    MonitorKind.MONITOR_OVERFLOW,
                                    MonitorKind.MONITOR_ROOT_LOST -> "内核监视状态"
                                    else -> "内核目录变化（未归属应用）"
                                }
                            }
                        }
                        AppText(
                            displayTitle,
                            style = MaterialTheme.typography.titleSmall,
                            fontWeight = FontWeight.Medium,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                    }
                    if (grouped.count > 1) StatusPill("×${grouped.count}", PillTone.INFO)
                    AppText(
                        SimpleDateFormat("HH:mm:ss", Locale.getDefault()).format(Date(record.timestampMs)),
                        style = MaterialTheme.typography.labelSmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    StatusPill(operationLabel(record), PillTone.NEUTRAL)
                    Spacer(Modifier.weight(1f))
                    StatusPill(resultLabel(record), resultTone)
                }
                Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
                    AppText(leaf, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    if (parentDir.isNotEmpty()) {
                        AppText(parentDir, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                    if (record.targetPath.isNotEmpty()) {
                        AppText("→ ${compactMonitorPath(record.targetPath).first}", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.primary, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                }
            }
        }
        if (state.historyMore) item {
            OutlinedButton(
                onClick = { state.monitorHistory(true) },
                enabled = state.connected && !state.busy,
                modifier = Modifier.fillMaxWidth(),
            ) { AppText("加载更早记录") }
        }
    }
    AnimatedVisibility(
        visible = showScrollTop,
        enter = fadeIn(),
        exit = fadeOut(),
        modifier = Modifier.align(Alignment.BottomEnd).padding(16.dp),
    ) {
        SmallFloatingActionButton(
            onClick = { coroutineScope.launch { listState.animateScrollToItem(0) } },
            containerColor = MaterialTheme.colorScheme.primaryContainer,
            contentColor = MaterialTheme.colorScheme.onPrimaryContainer,
        ) {
            Glyph("arrow_up", "回到顶部", tint = MaterialTheme.colorScheme.onPrimaryContainer)
        }
    }
    }
    if (help) AlertDialog(
        onDismissRequest = { help = false },
        title = { AppText("记录说明") },
        text = { AppText("应用调用显示实际返回结果；目录变化的来源或结果可能未知。搜索匹配已加载的记录，可加载更早记录继续查找。历史按保留数量淘汰。") },
        confirmButton = { TextButton(onClick = { help = false }) { AppText("知道了") } },
    )
    if (settings) AlertDialog(
        onDismissRequest = { settings = false },
        title = { AppText("监视设置") },
        text = { Box(Modifier.heightIn(max = 500.dp)) { MonitorControls(state) } },
        confirmButton = { TextButton(onClick = { settings = false }) { AppText("完成") } },
    )
    if (filtering) MonitorFilterDialog(state, filter) { filtering = false }
    if (clearing) AlertDialog(
        onDismissRequest = { clearing = false },
        title = { AppText("清除所有监视记录？") },
        text = { AppText("会删除服务中保留及已经保存的全部记录，包括当前筛选未显示的记录。文件和监视规则不受影响，新的操作仍会继续记录。") },
        confirmButton = { TextButton(onClick = { state.clearMonitorHistory(); clearing = false }) { AppText("清除全部") } },
        dismissButton = { TextButton(onClick = { clearing = false }) { AppText("取消") } },
    )
    selected?.let { record ->
        val app = state.apps.firstOrNull { it.packageName == record.packageName && it.uid == record.uid }
        val appRule = app?.let { state.ruleFor(it) }
        val appIsolated = appRule != null && !appRule.disabled
        val appSupported = app != null && app.uid % 100000 in 10000..19999
        val relativeFolder = extractPublicRelativeFolder(record.path, record.directory)
        val alreadyAllowed = app != null && relativeFolder != null && relativeFolder in state.policyFor(app).whitelistDirsList
        AlertDialog(
            onDismissRequest = { selected = null },
            title = { AppText(app?.name ?: "记录详情") },
            text = {
                SelectionContainer {
                    Column(Modifier.heightIn(max = 440.dp).verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                        StatusPill(resultLabel(record), if (record.operation.isEmpty()) PillTone.NEUTRAL else if (record.operationSucceeded) PillTone.SUCCESS else PillTone.DANGER)
                        PathLabel("路径", record.path)
                        if (record.targetPath.isNotEmpty()) PathLabel("目标", record.targetPath)
                        if (record.resolvedPath.isNotEmpty()) PathLabel("隔离空间", record.resolvedPath)
                        AppText("操作：${record.operation.ifEmpty { kindLabel(record.kind) }}")
                        AppText("时间：${SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS", Locale.getDefault()).format(Date(record.timestampMs))}")
                        AppText("应用：${record.packageName.ifEmpty { "未知" }}\nUID ${record.uid} · PID ${record.pid}")
                        if (app != null && appSupported && state.connected) {
                            Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                                Button(
                                    onClick = {
                                        selected = null
                                        openApp(app)
                                    },
                                    enabled = !state.busy,
                                    modifier = Modifier.weight(1f),
                                ) { AppText(if (appIsolated) "隔离配置" else "开启隔离") }
                                if (relativeFolder != null && !alreadyAllowed) {
                                    OutlinedButton(
                                        onClick = {
                                            state.allowFolderFromMonitor(app, relativeFolder)
                                            selected = null
                                        },
                                        enabled = !state.busy,
                                        modifier = Modifier.weight(1f),
                                    ) { AppText("放行 $relativeFolder", maxLines = 1, overflow = TextOverflow.Ellipsis) }
                                }
                            }
                        }
                        if (record.operation.isNotEmpty()) AppText("来源：应用内调用上报；不覆盖直接系统调用或之后加载的原生库。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                        else AppText("来源：内核文件变化通知；不能据此判定一次应用调用的成功或失败。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                }
            },
            confirmButton = { TextButton(onClick = { selected = null }) { AppText("关闭") } },
            dismissButton = {
                Row {
                    TextButton(onClick = {
                        (context.getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager).setPrimaryClip(ClipData.newPlainText("文件路径", record.path))
                        state.notice = "路径已复制"
                    }) { AppText("复制路径") }
                    if (app != null) TextButton(onClick = { selected = null; openApp(app) }) { AppText("应用详情") }
                }
            },
        )
    }
}

internal fun operationLabel(record: MonitorRecord): String = when (record.operation) {
    "media_query" -> "查询媒体存储"
    "media_type" -> "读取媒体类型"
    "media_insert" -> "写入媒体存储"
    "media_update" -> "更新媒体记录"
    "media_open" -> "打开媒体文件"
    "download_query" -> "查询下载管理器"
    "download_type" -> "读取下载类型"
    "download_insert" -> "创建下载任务"
    "download_update" -> "更新下载记录"
    "download_open" -> "打开下载文件"
    "external_query" -> "查询存储文档"
    "external_type" -> "读取存储文档类型"
    "external_insert" -> "创建存储文档"
    "external_update" -> "更新存储文档"
    "external_open" -> "打开存储文档"
    "external_delete" -> "删除存储文档"
    "open(create)", "openat(create)" -> "打开（请求创建）"
    "open", "openat" -> "打开文件"
    "mkdir", "mkdirat" -> "创建文件夹"
    "unlink", "unlinkat" -> "删除"
    "rename", "renameat" -> "重命名"
    else -> kindLabel(record.kind)
}

internal fun resultLabel(record: MonitorRecord): String = if (record.operation.isEmpty()) "文件变化 · 结果未知" else
    (if (record.operationSucceeded) "成功" else "失败 · " + when (record.resultErrno) {
        2 -> "文件不存在"; 13, 1 -> "没有访问权限"; 17 -> "文件已存在"; 28 -> "存储空间不足"; 30 -> "只读存储"
        else -> "错误 ${record.resultErrno}"
    }) +
        (if (record.isolated) " · 隔离空间" else " · 公共空间")

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun MonitorFilterDialog(state: ManagerState, initial: MonitorReadRequest, close: () -> Unit) {
    var keyword by remember { mutableStateOf(initial.pathKeyword) }
    var mode by remember { mutableStateOf(initial.packageMode) }
    var packages by remember { mutableStateOf(initial.packagesList.toSet()) }
    var exclude by remember { mutableStateOf(initial.excludeOwnFiles) }
    var result by remember { mutableStateOf(initial.resultFilter) }
    var kinds by remember { mutableStateOf(initial.kindsList.toSet()) }
    var appSearch by remember { mutableStateOf("") }
    var appTab by remember { mutableStateOf(0) } // 0=user+logged, 1=recent logged, 2=all, 3=selected
    val loggedPackages = remember(state.logs) {
        state.logs.mapNotNull { it.packageName.takeIf(String::isNotBlank) }.toSet()
    }
    val allCandidates = remember(state.apps, loggedPackages) {
        val known = state.apps.associateBy { it.packageName }
        val extras = loggedPackages.filterNot { it in known }.map { pkg ->
            ManagedApp(pkg, pkg, -1, false, null, false)
        }
        state.apps + extras
    }
    val filteredApps = remember(allCandidates, packages, loggedPackages, appSearch, appTab, mode) {
        if (mode == 0) emptyList()
        else allCandidates.filter { app ->
            val matchesTab = when (appTab) {
                1 -> app.packageName in loggedPackages
                2 -> true
                3 -> app.packageName in packages
                else -> !app.system || app.packageName in packages || app.packageName in loggedPackages
            }
            matchesTab && matchesAppQuery(app, appSearch)
        }.sortedWith(
            compareByDescending<ManagedApp> { it.packageName in packages }
                .thenByDescending { it.packageName in loggedPackages }
                .thenBy { it.system }
                .thenBy { it.name.lowercase() },
        )
    }
    LaunchedEffect(filteredApps) {
        if (filteredApps.isNotEmpty()) {
            state.ensureIconsForPackages(filteredApps.take(40).map { it.packageName })
        }
    }
    val packageSelectionInvalid = mode != 0 && packages.isEmpty()
    val canApply = state.connected && !state.busy && !packageSelectionInvalid && packages.size <= 256 && keyword.length <= 4096
    val glass = LocalGlassStyle.current

    Dialog(
        onDismissRequest = close,
        properties = DialogProperties(usePlatformDefaultWidth = false, decorFitsSystemWindows = false),
    ) {
        SyncSystemBarsEffect(dark = glass.dark)
        Box(Modifier.fillMaxSize()) {
            LiquidGlassBackdrop()
            Surface(
                Modifier.fillMaxSize(),
                color = if (glass.enabled) Color.Transparent else MaterialTheme.colorScheme.background,
            ) {
                Column(Modifier.fillMaxSize()) {
                    val topBarModifier = if (glass.enabled) {
                        Modifier.fillMaxWidth().background(glassTopBarBrush())
                    } else {
                        Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.surface)
                    }
                    Box(topBarModifier) {
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .statusBarsPadding()
                                .heightIn(min = 64.dp)
                                .padding(horizontal = 8.dp, vertical = 8.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(4.dp),
                        ) {
                            IconButton(onClick = close) { Glyph("close", "取消") }
                            AppText(
                                "筛选监视记录",
                                Modifier.weight(1f),
                                style = MaterialTheme.typography.titleMedium,
                                fontWeight = FontWeight.SemiBold,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                            TextButton(
                                onClick = {
                                    keyword = ""; mode = 0; packages = emptySet()
                                    exclude = false; result = 0; kinds = emptySet(); appSearch = ""
                                },
                            ) { AppText("重置") }
                            Button(
                                onClick = {
                                    state.monitorFilter(
                                        MonitorReadRequest.newBuilder().setPathKeyword(keyword.trim()).setPackageMode(mode)
                                            .addAllPackages(packages).setExcludeOwnFiles(exclude)
                                            .setResultFilter(result).addAllKinds(kinds).build(),
                                    )
                                    close()
                                },
                                enabled = canApply,
                                shape = RoundedCornerShape(999.dp),
                                modifier = Modifier.padding(end = 6.dp),
                            ) { AppText("应用") }
                        }
                    }
                    HorizontalDivider(
                        color = if (glass.enabled) {
                            Color.White.copy(alpha = if (glass.dark) 0.14f else 0.55f)
                        } else {
                            LocalStatusPalette.current.cardBorder.copy(alpha = 0.7f)
                        },
                    )
                    LazyColumn(
                        modifier = Modifier.weight(1f).fillMaxWidth().navigationBarsPadding().imePadding(),
                        contentPadding = PaddingValues(horizontal = 16.dp, vertical = 14.dp),
                        verticalArrangement = Arrangement.spacedBy(12.dp),
                    ) {
                        item {
                            SectionCard {
                                OutlinedTextField(
                                    value = keyword,
                                    onValueChange = { keyword = it },
                                    modifier = Modifier.fillMaxWidth(),
                                    label = { AppText("路径包含关键词") },
                                    singleLine = true,
                                    trailingIcon = {
                                        if (keyword.isNotEmpty()) IconButton(onClick = { keyword = "" }) { Glyph("close", "清除") }
                                    },
                                )
                                Row(
                                    Modifier.fillMaxWidth().clickable { exclude = !exclude },
                                    verticalAlignment = Alignment.CenterVertically,
                                ) {
                                    Checkbox(exclude, { exclude = it })
                                    AppText("排除属于应用的文件")
                                }
                            }
                        }
                        item {
                            SectionCard {
                                Heading("结果筛选")
                                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                                    for ((value, name) in listOf(0 to "全部", 1 to "成功", 2 to "失败", 3 to "隔离空间", 4 to "文件变化")) {
                                        FilterChip(result == value, { result = value }, label = { AppText(name) })
                                    }
                                }
                                Heading("操作类型")
                                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                                    for ((name, values) in listOf(
                                        "全部" to emptySet(),
                                        "创建" to setOf(MonitorKind.MONITOR_CREATE),
                                        "打开" to setOf(MonitorKind.MONITOR_OPEN),
                                        "读取" to setOf(MonitorKind.MONITOR_ACCESS),
                                        "写入" to setOf(MonitorKind.MONITOR_MODIFY, MonitorKind.MONITOR_CLOSE_WRITE),
                                        "删除" to setOf(MonitorKind.MONITOR_DELETE),
                                        "重命名" to setOf(MonitorKind.MONITOR_MOVED_FROM, MonitorKind.MONITOR_MOVED_TO),
                                    )) {
                                        FilterChip(kinds == values, { kinds = values }, label = { AppText(name) })
                                    }
                                }
                            }
                        }
                        item {
                            SectionCard {
                                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                                    Heading("应用筛选")
                                    if (mode != 0) {
                                        AppText("已选 ${packages.size} 个", style = MaterialTheme.typography.labelMedium, color = MaterialTheme.colorScheme.primary)
                                    }
                                }
                                FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                                    for ((value, name) in listOf(0 to "全部应用", 1 to "仅显示（白名单）", 2 to "排除（黑名单）")) {
                                        FilterChip(mode == value, { mode = value }, label = { AppText(name) })
                                    }
                                }
                                if (mode != 0) {
                                    OutlinedTextField(
                                        value = appSearch,
                                        onValueChange = { appSearch = it },
                                        modifier = Modifier.fillMaxWidth(),
                                        singleLine = true,
                                        placeholder = { AppText("搜索应用名称或包名") },
                                        leadingIcon = { Glyph("search", null) },
                                        trailingIcon = {
                                            if (appSearch.isNotEmpty()) IconButton(onClick = { appSearch = "" }) { Glyph("close", "清除") }
                                        },
                                        shape = RoundedCornerShape(16.dp),
                                    )
                                    FlowRow(
                                        Modifier.fillMaxWidth(),
                                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                                        verticalArrangement = Arrangement.spacedBy(6.dp),
                                    ) {
                                        FilterChip(appTab == 0, { appTab = 0 }, label = { AppText("常用/用户") })
                                        FilterChip(appTab == 1, { appTab = 1 }, label = { AppText("最近有记录 (${loggedPackages.size})") })
                                        FilterChip(appTab == 2, { appTab = 2 }, label = { AppText("含系统应用") })
                                        FilterChip(appTab == 3, { appTab = 3 }, label = { AppText("已选 (${packages.size})") })
                                    }
                                    Row(
                                        Modifier.fillMaxWidth(),
                                        verticalAlignment = Alignment.CenterVertically,
                                        horizontalArrangement = Arrangement.SpaceBetween,
                                    ) {
                                        AppText("${filteredApps.size} 个可选应用", style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                                        Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                                            TextButton(
                                                onClick = {
                                                    val visiblePkgs = filteredApps.map { it.packageName }.toSet()
                                                    packages = if (visiblePkgs.isNotEmpty() && visiblePkgs.all { it in packages }) {
                                                        packages - visiblePkgs
                                                    } else {
                                                        (packages + visiblePkgs).take(256).toSet()
                                                    }
                                                },
                                                contentPadding = PaddingValues(horizontal = 6.dp, vertical = 0.dp),
                                            ) { AppText("全选当前") }
                                            if (packages.isNotEmpty()) {
                                                TextButton(
                                                    onClick = { packages = emptySet() },
                                                    contentPadding = PaddingValues(horizontal = 6.dp, vertical = 0.dp),
                                                ) { AppText("清空") }
                                            }
                                        }
                                    }
                                    if (packageSelectionInvalid) {
                                        AppText(
                                            if (mode == 1) "白名单模式下请至少勾选 1 个应用。" else "黑名单模式下请至少勾选 1 个要排除的应用。",
                                            style = MaterialTheme.typography.bodySmall,
                                            color = MaterialTheme.colorScheme.error,
                                        )
                                    }
                                }
                            }
                        }
                        if (mode != 0 && filteredApps.isEmpty()) {
                            item {
                                EmptyState("没有匹配的应用", "可切换上方分类或清空搜索。", icon = "apps")
                            }
                        }
                        if (mode != 0) {
                            items(filteredApps, key = { it.packageName }) { app ->
                                val isChecked = app.packageName in packages
                                val hasLogs = app.packageName in loggedPackages
                                val icon = state.appIcons[app.packageName] ?: app.icon
                                SectionCard(
                                    onClick = {
                                        packages = if (isChecked) packages - app.packageName
                                        else if (packages.size < 256) packages + app.packageName
                                        else packages
                                    },
                                    containerColor = if (isChecked) MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.28f) else MaterialTheme.colorScheme.surface,
                                    contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp),
                                ) {
                                    Row(
                                        modifier = Modifier.fillMaxWidth(),
                                        verticalAlignment = Alignment.CenterVertically,
                                        horizontalArrangement = Arrangement.spacedBy(10.dp),
                                    ) {
                                        Checkbox(checked = isChecked, onCheckedChange = null)
                                        if (icon != null) {
                                            Image(icon, null, Modifier.size(32.dp).clip(RoundedCornerShape(8.dp)))
                                        } else {
                                            IconBadge("apps", MaterialTheme.colorScheme.onSurfaceVariant, MaterialTheme.colorScheme.surfaceContainerHigh, size = 32.dp, iconSize = 16.dp)
                                        }
                                        Column(Modifier.weight(1f)) {
                                            Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                                                AppText(app.name, Modifier.weight(1f, fill = false), style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                                if (hasLogs) StatusPill("有记录", PillTone.INFO)
                                            }
                                            AppText(app.packageName, style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
