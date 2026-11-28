package com.yg.storageisolation.ui

import android.text.format.Formatter
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateMapOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Job
import kotlinx.coroutines.TimeoutCancellationException
import kotlinx.coroutines.launch
import yg.storage_isolation.v1.ManagerFileRequest
import yg.storage_isolation.v1.ManagerSpace

@Composable
internal fun SpaceManagementScreen(state: ManagerState, open: (ManagedApp) -> Unit, publicFiles: () -> Unit) {
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val usage = remember { mutableStateMapOf<String, ManagerSpace?>() }
    var scan by remember { mutableStateOf<Job?>(null) }
    val applications = state.apps.filter { state.ruleFor(it) != null }
    val policies = applications.associateWith(state::policyFor)
    val paths = policies.mapValues { LocalRules.root(it.value) }
    val ordered = applications.sortedByDescending { usage[paths.getValue(it)]?.bytes ?: -1L }
    val maxBytes = ordered.mapNotNull { usage[paths.getValue(it)]?.bytes }.maxOrNull()?.coerceAtLeast(1L) ?: 1L
    val totalScannedBytes = usage.values.filterNotNull().sumOf { it.bytes }

    Page {
        item {
            SectionCard {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    IconBadge("space", tint = MaterialTheme.colorScheme.tertiary, containerColor = MaterialTheme.colorScheme.tertiaryContainer, size = 44.dp, iconSize = 22.dp)
                    Column(Modifier.weight(1f)) {
                        Heading("隔离空间占用", "统计当前用户已配置应用的私有空间大小")
                    }
                }
                if (usage.isNotEmpty()) {
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        MetricBlock("已统计空间", Formatter.formatShortFileSize(context, totalScannedBytes), Modifier.weight(1f), highlight = true)
                        MetricBlock("已扫描应用", "${usage.size} / ${applications.size}", Modifier.weight(1f))
                    }
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                    Button(
                        onClick = {
                            usage.clear()
                            scan = scope.launch {
                                try {
                                    for (app in applications) {
                                        val key = paths.getValue(app)
                                        val policy = policies.getValue(app)
                                        val request = ManagerFileRequest.newBuilder().setPackageName(app.packageName)
                                            .setUserId(policy.userId).setStorageLocation(policy.storageLocation).build()
                                        try {
                                            usage[key] = state.spaceUsage(request)
                                        } catch (_: TimeoutCancellationException) {
                                            usage[key] = null
                                        } catch (error: CancellationException) {
                                            throw error
                                        } catch (_: java.io.IOException) {
                                            usage[key] = null
                                        }
                                    }
                                } finally {
                                    scan = null
                                }
                            }
                        },
                        enabled = state.connected && !state.busy && scan == null && applications.isNotEmpty(),
                        modifier = Modifier.weight(1f),
                    ) { AppText("统计隔离空间") }
                    if (scan != null) {
                        OutlinedButton(onClick = { scan?.cancel() }, modifier = Modifier.weight(1f)) { AppText("取消统计") }
                    } else {
                        OutlinedButton(onClick = publicFiles, modifier = Modifier.weight(1f)) { AppText("公共文件") }
                    }
                }
                if (scan != null) {
                    val done = usage.size
                    LinearProgressIndicator(progress = { (done.toFloat() / applications.size.coerceAtLeast(1)).coerceIn(0f, 1f) }, modifier = Modifier.fillMaxWidth())
                    AppText("已检查 $done / ${applications.size} 个应用", style = MaterialTheme.typography.bodySmall)
                }
            }
        }
        if (!state.connected) item { Info("请先在概览页连接隔离服务。", true) }
        else if (applications.isEmpty()) item { EmptyState("没有已配置的应用", "保存应用的隔离规则后，可在这里统计目录占用。", icon = "space") }
        items(ordered, key = { it.packageName }) { app ->
            val key = paths.getValue(app)
            val result = usage[key]
            SectionCard {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    if (app.icon != null) {
                        Image(app.icon, null, Modifier.size(40.dp).clip(RoundedCornerShape(10.dp)))
                    } else {
                        Box(Modifier.size(40.dp).background(MaterialTheme.colorScheme.surfaceContainerHigh, RoundedCornerShape(10.dp)), contentAlignment = Alignment.Center) {
                            Glyph("apps", null)
                        }
                    }
                    Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                        Heading(app.name, storageLocations.firstOrNull { it.first == policies.getValue(app).storageLocation }?.second ?: "隔离目录")
                    }
                    if (result != null) {
                        StatusPill((if (result.truncated) "≥ " else "") + Formatter.formatShortFileSize(context, result.bytes), PillTone.INFO)
                    }
                }
                if (result != null) {
                    LinearProgressIndicator(
                        progress = { (result.bytes.toFloat() / maxBytes).coerceIn(0.02f, 1f) },
                        modifier = Modifier.fillMaxWidth(),
                    )
                }
                AppText(
                    when {
                        result != null -> (if (result.truncated) "至少 " else "") + "${Formatter.formatShortFileSize(context, result.bytes)} · ${result.files} 个文件"
                        usage.containsKey(key) -> "目录尚未建立或无法读取"
                        else -> "尚未统计"
                    },
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    if (result != null) TextButton(onClick = { state.fileSpace = result }) { AppText("查看明细") }
                    TextButton(onClick = { open(app) }, enabled = state.connected && scan == null) { AppText("管理文件") }
                }
            }
        }
    }
}
