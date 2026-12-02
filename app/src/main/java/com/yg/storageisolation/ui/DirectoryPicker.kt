package com.yg.storageisolation.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.selection.toggleable
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.Checkbox
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Surface
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.launch
import yg.storage_isolation.v1.ManagerFilePlan
import yg.storage_isolation.v1.ManagerFileRequest
import yg.storage_isolation.v1.ManagerFiles
import yg.storage_isolation.v1.MsgType

@Composable
internal fun DirectoryPicker(
    state: ManagerState,
    app: ManagedApp? = null,
    userId: Int = state.userId,
    initialSelection: List<String>? = null,
    fixedSelection: Set<String> = emptySet(),
    title: String? = null,
    saveError: String = "",
    done: (List<String>?) -> Unit,
) {
    var relative by remember(app?.packageName) { mutableStateOf("") }
    var offset by remember { mutableStateOf(0) }
    var reloadKey by remember { mutableStateOf(0) }
    var preparing by remember { mutableStateOf(false) }
    var files by remember { mutableStateOf(ManagerFiles.getDefaultInstance()) }
    var loading by remember { mutableStateOf(true) }
    var error by remember { mutableStateOf("") }
    var selected by remember { mutableStateOf(initialSelection.orEmpty().toSet() + fixedSelection) }
    val coroutineScope = rememberCoroutineScope()
    val keyboard = LocalSoftwareKeyboardController.current
    val segments = if (relative.isEmpty()) emptyList() else relative.split('/')
    LaunchedEffect(Unit) { keyboard?.hide() }
    LaunchedEffect(app?.packageName, userId, relative, offset, reloadKey) {
        loading = true
        error = ""
        if (offset == 0) files = ManagerFiles.getDefaultInstance()
        try {
            val request = ManagerFileRequest.newBuilder().setSharedStorage(app == null)
                .setUserId(app?.uid?.div(100000) ?: userId).setPackageName(app?.packageName.orEmpty())
                .setRelativePath(relative).setOffset(offset)
            if (app != null) request.setStorageLocation(state.policyFor(app).storageLocation)
            val result = state.client.call(MsgType.MSG_MANAGER_FILES, request.build()) { ManagerFiles.parseFrom(it.payload) }
            files = if (offset == 0) result else result.toBuilder().clearEntries()
                .addAllEntries((files.entriesList + result.entriesList).distinctBy { it.name }).build()
        } catch (cancelled: CancellationException) {
            throw cancelled
        } catch (_: java.io.IOException) {
            error = "目录尚未创建或无法读取。请确认服务已连接，来源应用已建立隔离空间。"
        } finally {
            loading = false
        }
    }
    val glass = LocalGlassStyle.current
    Dialog(
        onDismissRequest = { done(null) },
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
                            Modifier
                                .fillMaxWidth()
                                .statusBarsPadding()
                                .heightIn(min = 64.dp)
                                .padding(horizontal = 8.dp, vertical = 8.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(4.dp),
                        ) {
                            IconButton(onClick = { done(null) }) { Glyph("close", "取消") }
                            AppText(
                                title ?: if (app == null) "选择文件夹" else "${app.name}的文件夹",
                                Modifier.weight(1f),
                                style = MaterialTheme.typography.titleMedium,
                                fontWeight = FontWeight.SemiBold,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                            Button(
                                onClick = { done(if (initialSelection != null) selected.sorted() else listOf(relative)) },
                                enabled = (initialSelection != null || relative.isNotEmpty()) && !loading && error.isEmpty() && !state.busy,
                                shape = RoundedCornerShape(999.dp),
                                modifier = Modifier.padding(end = 6.dp),
                            ) { AppText(if (state.busy) "保存中" else "确定") }
                        }
                    }
                    HorizontalDivider(
                        color = if (glass.enabled) {
                            Color.White.copy(alpha = if (glass.dark) 0.14f else 0.55f)
                        } else {
                            LocalStatusPalette.current.cardBorder.copy(alpha = 0.7f)
                        },
                    )
                Row(
                    Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()).padding(horizontal = 16.dp, vertical = 8.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(4.dp),
                ) {
                    FilterChip(relative.isEmpty(), { if (!loading) { relative = ""; offset = 0 } }, label = { AppText("全部文件夹") })
                    segments.forEachIndexed { idx, segment ->
                        Glyph("forward", null, Modifier.size(16.dp), MaterialTheme.colorScheme.onSurfaceVariant)
                        val target = segments.take(idx + 1).joinToString("/")
                        FilterChip(idx == segments.lastIndex, { if (!loading) { relative = target; offset = 0 } }, label = { AppText(segment) })
                    }
                }
                LazyColumn(
                    Modifier.weight(1f).fillMaxWidth(),
                    contentPadding = PaddingValues(horizontal = 16.dp, vertical = 6.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    if (!loading && initialSelection != null && relative.isNotEmpty()) {
                        item(key = "__current_directory__") {
                            val fromTemplate = fixedSelection.any { ManagerValidation.within(it, relative) }
                            SectionCard(
                                containerColor = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.35f),
                                contentPadding = PaddingValues(horizontal = 12.dp, vertical = 10.dp),
                            ) {
                                Row(
                                    Modifier.fillMaxWidth().toggleable(
                                        relative in selected || fromTemplate,
                                        enabled = !fromTemplate && !state.busy,
                                        role = Role.Checkbox,
                                        onValueChange = { selected = if (it) selected + relative else selected - relative },
                                    ),
                                    verticalAlignment = Alignment.CenterVertically,
                                ) {
                                    Checkbox(relative in selected || fromTemplate, null)
                                    Glyph("files", null, tint = MaterialTheme.colorScheme.primary)
                                    Column(Modifier.weight(1f).padding(horizontal = 12.dp)) {
                                        AppText(relative.substringAfterLast('/'), fontWeight = FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                        AppText(if (fromTemplate) "当前文件夹 · 模板已包含" else "勾选当前文件夹", style = MaterialTheme.typography.labelSmall)
                                    }
                                }
                            }
                        }
                    }
                    if (loading) item { AppText("正在读取…", Modifier.padding(20.dp)) }
                    if (error.isNotEmpty()) {
                        item { Info(error, true) }
                        if (app != null && relative.isEmpty() && !loading) {
                            item {
                                OutlinedButton(
                                    onClick = {
                                        preparing = true
                                        coroutineScope.launch {
                                            try {
                                                val plan = state.client.call(
                                                    MsgType.MSG_MANAGER_PREPARE_STORAGE,
                                                    ManagerFileRequest.newBuilder().setUserId(app.uid / 100000)
                                                        .setPackageName(app.packageName).build(),
                                                ) { ManagerFilePlan.parseFrom(it.payload) }
                                                if (plan.ok) {
                                                    error = ""
                                                    reloadKey++
                                                } else if (plan.error.isNotEmpty()) {
                                                    error = plan.error
                                                }
                                            } catch (cancelled: CancellationException) {
                                                throw cancelled
                                            } catch (err: Exception) {
                                                error = err.message ?: error
                                            } finally {
                                                preparing = false
                                            }
                                        }
                                    },
                                    enabled = state.connected && !preparing && !state.busy,
                                    modifier = Modifier.fillMaxWidth(),
                                ) { AppText("准备隔离目录") }
                            }
                        }
                    }
                    items(files.entriesList.filter { it.directory && !it.symlink }.sortedBy { it.name.lowercase() }, key = { it.name }) { entry ->
                        val path = if (relative.isEmpty()) entry.name else "$relative/${entry.name}"
                        val fromTemplate = fixedSelection.any { ManagerValidation.within(it, path) }
                        SectionCard(contentPadding = PaddingValues(horizontal = 10.dp, vertical = 6.dp)) {
                            Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                                if (initialSelection != null) {
                                    Row(
                                        Modifier.weight(1f).toggleable(
                                            path in selected || fromTemplate,
                                            enabled = !loading && !fromTemplate && !state.busy,
                                            role = Role.Checkbox,
                                            onValueChange = { selected = if (it) selected + path else selected - path },
                                        ),
                                        verticalAlignment = Alignment.CenterVertically,
                                    ) {
                                        Checkbox(path in selected || fromTemplate, null)
                                        Glyph("files", null, tint = MaterialTheme.colorScheme.primary)
                                        AppText(entry.name, Modifier.weight(1f).padding(horizontal = 10.dp), maxLines = 1, overflow = TextOverflow.Ellipsis)
                                        if (fromTemplate) StatusPill("模板", PillTone.INFO)
                                    }
                                    IconButton(onClick = { relative = path; offset = 0 }, enabled = !loading && !state.busy) {
                                        Glyph("forward", "打开${entry.name}")
                                    }
                                } else {
                                    TextButton(onClick = { relative = path; offset = 0 }, enabled = !loading, modifier = Modifier.weight(1f)) {
                                        Glyph("files", null, tint = MaterialTheme.colorScheme.primary)
                                        AppText(entry.name, Modifier.weight(1f).padding(horizontal = 10.dp), maxLines = 1, overflow = TextOverflow.Ellipsis)
                                        if (fromTemplate) StatusPill("模板", PillTone.INFO)
                                        Glyph("forward", "打开${entry.name}")
                                    }
                                }
                            }
                        }
                    }
                    if (!loading && error.isEmpty() && files.entriesList.none { it.directory && !it.symlink }) {
                        item { AppText("没有子文件夹", Modifier.padding(20.dp), color = MaterialTheme.colorScheme.onSurfaceVariant) }
                    }
                    if (files.hasMore) {
                        item { TextButton(onClick = { offset = files.entriesCount }, enabled = !loading) { AppText("加载更多") } }
                    }
                }
                HorizontalDivider(
                    color = if (glass.enabled) {
                        Color.White.copy(alpha = if (glass.dark) 0.14f else 0.55f)
                    } else {
                        LocalStatusPalette.current.cardBorder.copy(alpha = 0.7f)
                    },
                )
                val bottomBarModifier = if (glass.enabled) {
                    Modifier.fillMaxWidth().background(glassTopBarBrush())
                } else {
                    Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.surface)
                }
                Box(bottomBarModifier) {
                    Column(
                        Modifier
                            .fillMaxWidth()
                            .navigationBarsPadding()
                            .imePadding()
                            .padding(horizontal = 16.dp, vertical = 12.dp),
                        verticalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        AppText(
                            if (initialSelection != null) "已选 ${selected.size} 个文件夹 · 点名称勾选，点箭头进入"
                            else relative.ifEmpty { "请选择文件夹" },
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                        if (saveError.isNotEmpty()) {
                            AppText("保存失败：$saveError", color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
                            TextButton(onClick = { state.refresh() }, enabled = !state.busy) { AppText("刷新配置") }
                        }
                    }
                }
            }
        }
        }
    }
}
