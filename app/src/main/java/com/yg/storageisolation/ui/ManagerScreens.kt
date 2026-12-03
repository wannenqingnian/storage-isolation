package com.yg.storageisolation.ui

import android.content.Intent
import android.net.Uri
import android.provider.Settings
import android.text.format.Formatter
import androidx.activity.compose.BackHandler
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.fadeIn
import androidx.compose.animation.fadeOut
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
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
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.selection.SelectionContainer
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.FilterChip
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.NavigationBar
import androidx.compose.material3.NavigationBarItem
import androidx.compose.material3.NavigationBarItemDefaults
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Slider
import androidx.compose.material3.SmallFloatingActionButton
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.Switch
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.saveable.rememberSaveable
import androidx.compose.runtime.saveable.rememberSaveableStateHolder
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import com.yg.storageisolation.daemon.DaemonLauncher
import com.yg.storageisolation.daemon.DiagnosticLogBundle
import com.yg.storageisolation.daemon.MagiskDenyList
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import yg.storage_isolation.v1.ExportBackend
import yg.storage_isolation.v1.ExportRule
import yg.storage_isolation.v1.ManagerRule
import yg.storage_isolation.v1.ManagerSettings
import yg.storage_isolation.v1.MonitorBackend
import yg.storage_isolation.v1.MonitorConfig
import yg.storage_isolation.v1.MonitorKind
import yg.storage_isolation.v1.MonitorRetention
import yg.storage_isolation.v1.StorageLocation

private val tabs = listOf("overview" to "首页", "apps" to "应用", "monitor" to "监视", "settings" to "设置")

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun ManagerScreens(state: ManagerState) {
    val pageStates = rememberSaveableStateHolder()
    var page by rememberSaveable { mutableStateOf("overview") }
    var selectedPackage by rememberSaveable { mutableStateOf("") }
    var selectedUserId by rememberSaveable { mutableStateOf(state.userId) }
    var filesParent by rememberSaveable { mutableStateOf("overview") }
    var libraryParent by rememberSaveable { mutableStateOf("overview") }
    var detailParent by rememberSaveable { mutableStateOf("apps") }
    var shared by rememberSaveable { mutableStateOf(true) }
    var relative by rememberSaveable { mutableStateOf("") }
    val app = (state.apps + state.otherUserApps).firstOrNull {
        it.packageName == selectedPackage && it.uid / 100000 == selectedUserId
    }
    val snackbars = remember { SnackbarHostState() }
    val context = LocalContext.current
    LaunchedEffect(page) {
        if (page in setOf("apps", "detail", "monitor", "space", "export", "library")) state.prepareAppList()
    }
    LaunchedEffect(state.monitorDetailPackage) {
        state.monitorDetailPackage?.let {
            detailParent = page
            selectedPackage = it
            selectedUserId = state.userId
            page = "detail"
            state.monitorDetailPackage = null
        }
    }
    LaunchedEffect(state.monitorFilterJump) {
        state.monitorFilterJump?.let { page = "monitor"; state.monitorFilterJump = null }
    }
    val createBackup = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) {
        if (it != null) state.exportBackup(it)
    }
    val openBackup = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { if (it != null) state.inspectBackup(it) }
    val createUserBackup = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("application/octet-stream")) {
        if (it != null) state.exportUserRules(it)
    }
    val createReport = rememberLauncherForActivityResult(ActivityResultContracts.CreateDocument("text/plain")) {
        if (it != null) state.exportProblemReport(it)
    }
    fun files(target: ManagedApp?, public: Boolean) {
        selectedPackage = target?.packageName ?: ""
        selectedUserId = target?.uid?.div(100000) ?: state.userId
        filesParent = page
        state.fileStorageLocation = null
        shared = public
        relative = ""
        page = "files"
    }
    val secondary = page in listOf("detail", "files", "space", "export", "library")
    fun back() {
        page = when (page) {
            "detail" -> detailParent
            "files" -> filesParent
            "space", "export" -> "overview"
            "library" -> libraryParent
            else -> "apps"
        }
    }
    BackHandler(secondary) { back() }
    LaunchedEffect(state.notice) {
        if (state.notice.isNotEmpty()) {
            val message = state.notice
            state.notice = ""
            snackbars.showSnackbar(message)
        }
    }
    LaunchedEffect(page, selectedPackage, shared, relative, state.connected, state.fileStorageLocation, state.fileRefresh) {
        if (page == "files" && state.connected) state.loadFiles(app, shared, relative)
    }
    val title = when (page) {
        "overview" -> "存储空间隔离"
        "detail" -> app?.name ?: "应用设置"
        "files" -> if (shared) "公共文件" else "隔离文件"
        "space" -> "空间管理"
        "export" -> "文件导出"
        "library" -> "目录模板"
        else -> tabs.firstOrNull { it.first == page }?.second ?: "存储空间隔离"
    }
    val glass = LocalGlassStyle.current
    val backdrop = rememberGlassBackdrop()
    CompositionLocalProvider(LocalGlassBackdrop provides if (glass.enabled) backdrop else null) {
        Box(Modifier.fillMaxSize()) {
            Box(Modifier.fillMaxSize().glassBackdropSource(backdrop, glass.enabled)) {
                LiquidGlassBackdrop()
                Scaffold(
                    containerColor = if (glass.enabled) Color.Transparent else MaterialTheme.colorScheme.background,
                    topBar = {
                        if (!glass.enabled) {
                            Column(Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.surface)) {
                                TopAppBar(
                                    colors = TopAppBarDefaults.topAppBarColors(
                                        containerColor = Color.Transparent,
                                        titleContentColor = MaterialTheme.colorScheme.onSurface,
                                    ),
                                    title = {
                                        Column {
                                            AppText(
                                                title,
                                                fontWeight = FontWeight.SemiBold,
                                                maxLines = 1,
                                                overflow = TextOverflow.Ellipsis,
                                            )
                                            if (page == "detail" && app != null) {
                                                AppText(
                                                    app.packageName,
                                                    style = MaterialTheme.typography.labelSmall,
                                                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                                                    maxLines = 1,
                                                    overflow = TextOverflow.Ellipsis,
                                                )
                                            }
                                        }
                                    },
                                    navigationIcon = {
                                        if (secondary) IconButton(onClick = { back() }) { Glyph("back", "返回") }
                                    },
                                    actions = {
                                        if (page != "monitor") {
                                            IconButton(onClick = { state.refresh() }, enabled = state.connected && !state.busy) {
                                                Glyph("refresh", "刷新状态")
                                            }
                                        }
                                    },
                                )
                                HorizontalDivider(color = LocalStatusPalette.current.cardBorder.copy(alpha = 0.65f))
                            }
                        } else {
                            // Reserve exact TopAppBar height while the real-time Liquid Glass bar floats above.
                            TopAppBar(
                                colors = TopAppBarDefaults.topAppBarColors(containerColor = Color.Transparent),
                                title = {},
                            )
                        }
                    },
                    bottomBar = {
                        if (!secondary && !glass.enabled) {
                            NavigationBar(
                                containerColor = MaterialTheme.colorScheme.surface,
                                tonalElevation = 0.dp,
                            ) {
                                for ((key, label) in tabs) {
                                    NavigationBarItem(
                                        selected = page == key,
                                        onClick = { page = key },
                                        icon = { Glyph(key, null) },
                                        label = { AppText(label) },
                                    )
                                }
                            }
                        }
                    },
                    snackbarHost = {
                        SnackbarHost(
                            snackbars,
                            modifier = if (glass.enabled && !secondary) Modifier.navigationBarsPadding().padding(bottom = 84.dp) else Modifier,
                        )
                    },
                ) { padding ->
                    Column(
                        Modifier
                            .padding(
                                top = padding.calculateTopPadding(),
                                bottom = if (glass.enabled) 0.dp else padding.calculateBottomPadding(),
                            )
                            .fillMaxSize(),
                    ) {
                        if (state.busy) LinearProgressIndicator(Modifier.fillMaxWidth())
                        Box(Modifier.fillMaxSize(), contentAlignment = Alignment.TopCenter) {
                            pageStates.SaveableStateProvider(if (page == "detail") "$page:$selectedUserId:$selectedPackage" else page) {
                                when (page) {
                        "overview" -> Overview(
                            state = state,
                            openApps = { page = "apps" },
                            openApp = { detailParent = "overview"; selectedPackage = it.packageName; selectedUserId = it.uid / 100000; page = "detail" },
                            openMonitor = { page = "monitor" },
                            files = { files(null, true) },
                            space = { page = "space" },
                            exports = { page = "export" },
                            library = { libraryParent = "overview"; page = "library" },
                        )
                        "space" -> SpaceManagementScreen(state, { files(it, false) }, { files(null, true) })
                        "apps" -> Applications(
                            state = state,
                            library = { libraryParent = "apps"; page = "library" },
                            openFiles = { files(it, false) },
                            select = { detailParent = "apps"; selectedPackage = it.packageName; selectedUserId = it.uid / 100000; page = "detail" },
                        )
                        "detail" -> if (app != null) AppDetails(state, app) { files(app, false) }
                        else EmptyState("应用已不可用", "请返回应用列表并刷新。")
                        "export" -> ExportScreen(state)
                        "monitor" -> MonitorScreen(state) {
                            detailParent = "monitor"
                            selectedPackage = it.packageName
                            selectedUserId = it.uid / 100000
                            page = "detail"
                        }
                        "library" -> RuleLibraryScreen(state)
                        "settings" -> SettingsScreen(
                            state = state,
                            backup = { createBackup.launch("存储空间隔离-配置.sisolation") },
                            restore = { openBackup.launch(arrayOf("*/*")) },
                            report = { createReport.launch("存储空间隔离-问题报告.txt") },
                            userBackup = { createUserBackup.launch("存储空间隔离-多用户规则.sisolation") },
                            templates = { libraryParent = "settings"; page = "library" },
                        )
                        "files" -> FilesScreen(
                            state = state,
                            app = app,
                            shared = shared,
                            relative = relative,
                            changeScope = { shared = it; relative = "" },
                            open = { relative = it },
                            more = { state.loadFiles(app, shared, relative, state.files.entriesCount) },
                        )
                    }
                }
            }
        }
                }
            }
            if (glass.enabled) {
                Box(
                    modifier = Modifier
                        .align(Alignment.TopCenter)
                        .fillMaxWidth()
                        .liquidGlassSurface(
                            shape = RoundedCornerShape(bottomStart = 24.dp, bottomEnd = 24.dp),
                            blurRadius = 16.dp,
                            refractionHeight = 14.dp,
                            refractionAmount = 16.dp,
                            chromaticAberration = true,
                            tintAlpha = if (glass.dark) 0.24f else 0.30f,
                            elevation = 8.dp,
                        ),
                ) {
                    TopAppBar(
                        colors = TopAppBarDefaults.topAppBarColors(
                            containerColor = Color.Transparent,
                            titleContentColor = MaterialTheme.colorScheme.onSurface,
                        ),
                        title = {
                            Column {
                                AppText(
                                    title,
                                    fontWeight = FontWeight.SemiBold,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis,
                                )
                                if (page == "detail" && app != null) {
                                    AppText(
                                        app.packageName,
                                        style = MaterialTheme.typography.labelSmall,
                                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                                        maxLines = 1,
                                        overflow = TextOverflow.Ellipsis,
                                    )
                                }
                            }
                        },
                        navigationIcon = {
                            if (secondary) IconButton(onClick = { back() }) { Glyph("back", "返回") }
                        },
                        actions = {
                            if (page != "monitor") {
                                IconButton(onClick = { state.refresh() }, enabled = state.connected && !state.busy) {
                                    Glyph("refresh", "刷新状态")
                                }
                            }
                        },
                    )
                }
                if (!secondary) {
                    LiquidGlassFloatingDock(
                        tabs = tabs,
                        selectedKey = page,
                        onSelect = { page = it },
                        modifier = Modifier.align(Alignment.BottomCenter),
                    )
                }
            }
        }
    }
    FileDialogs(state)
    state.pendingPolicySync?.let { (source, candidates) ->
        RelatedPolicySyncDialog(
            state = state,
            source = source,
            candidates = candidates,
            onDismiss = { state.pendingPolicySync = null },
        )
    }
    state.mediaPreview?.let { request -> MediaPreview(state, request) { state.mediaPreview = null } }
    if (state.preview != null) AlertDialog(
        onDismissRequest = { state.preview = null },
        title = { AppText("只读文本预览") },
        text = {
            SelectionContainer {
                AppText(
                    state.preview ?: "",
                    Modifier.heightIn(max = 440.dp).verticalScroll(rememberScrollState()),
                    style = MaterialTheme.typography.bodySmall,
                    fontFamily = FontFamily.Monospace,
                )
            }
        },
        confirmButton = { TextButton(onClick = { state.preview = null }) { AppText("关闭") } },
    )
    state.userRulePreview?.let { backup ->
        var selected by remember(backup) { mutableStateOf(emptySet<Int>()) }
        val byUser = remember(backup) { backup.rulesList.groupBy { it.policy.userId }.toSortedMap() }
        val needsStop = state.restoreNeedsStop(setOf(RestoreSection.ISOLATION))
        AlertDialog(
            onDismissRequest = { state.cancelUserRuleImport() },
            title = { AppText("选择要恢复的 Android 用户") },
            text = {
                Column(Modifier.heightIn(max = 420.dp).verticalScroll(rememberScrollState())) {
                    AppText("按相同用户编号和应用包名匹配。未匹配的规则会跳过，目录模板以备份时展开的目录恢复。")
                    for ((user, entries) in byUser) {
                        ToggleLine("用户 $user · ${entries.size} 条规则", user in selected) {
                            selected = if (it) selected + user else selected - user
                        }
                    }
                    if (needsStop) AppText("请先停止导出和监视服务。", color = MaterialTheme.colorScheme.error)
                }
            },
            confirmButton = {
                Button(
                    onClick = { state.restoreUserRules(selected) },
                    enabled = state.connected && !state.busy && !needsStop && selected.isNotEmpty(),
                ) { AppText("恢复所选用户") }
            },
            dismissButton = { TextButton(onClick = { state.cancelUserRuleImport() }) { AppText("取消") } },
        )
    }
    state.updateInfo?.let { update ->
        val apkAsset = update.apkAsset
        val zygiskAsset = update.zygiskAsset
        val downloadedApk = state.updateDownloadedApk
        AlertDialog(
            onDismissRequest = { if (!state.updateDownloading) state.dismissUpdate() },
            title = { AppText("发现新版本 ${update.version}") },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    SelectionContainer {
                        AppText(
                            update.notes.ifBlank { "请查看发布页获取更新内容。" },
                            Modifier.heightIn(max = 260.dp).verticalScroll(rememberScrollState()),
                        )
                    }
                    if (apkAsset != null) {
                        val sizeText = if (apkAsset.sizeBytes > 0) {
                            " · ${Formatter.formatShortFileSize(context, apkAsset.sizeBytes)}"
                        } else ""
                        AppText(
                            "安装包：${apkAsset.name}$sizeText",
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                    if (state.updateDownloading || state.updateDownloadProgress != null) {
                        val progress = state.updateDownloadProgress
                        if (progress != null) {
                            LinearProgressIndicator(
                                progress = { progress },
                                modifier = Modifier.fillMaxWidth(),
                            )
                        } else {
                            LinearProgressIndicator(modifier = Modifier.fillMaxWidth())
                        }
                    }
                    if (state.updateDownloadText.isNotEmpty()) {
                        AppText(
                            state.updateDownloadText,
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.primary,
                        )
                    }
                    if (state.updateDownloadError.isNotEmpty()) {
                        AppText(
                            state.updateDownloadError,
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.error,
                        )
                    }
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        if (zygiskAsset != null) {
                            OutlinedButton(
                                onClick = { state.downloadZygiskModule(update) },
                                enabled = !state.updateDownloading,
                                modifier = Modifier.weight(1f),
                            ) {
                                AppText("下载 Zygisk 模块", maxLines = 1, overflow = TextOverflow.Ellipsis)
                            }
                        }
                        TextButton(
                            onClick = {
                                context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(update.releaseUrl)))
                            },
                        ) { AppText("打开发布页") }
                    }
                }
            },
            confirmButton = {
                if (apkAsset != null) {
                    Button(
                        onClick = {
                            if (downloadedApk != null && downloadedApk.isFile) {
                                state.installDownloadedApk(downloadedApk)
                            } else {
                                state.downloadAndInstallUpdate(update)
                            }
                        },
                        enabled = !state.updateDownloading,
                    ) {
                        AppText(
                            when {
                                state.updateDownloading -> "下载中…"
                                downloadedApk != null && downloadedApk.isFile -> "立即安装"
                                else -> "下载并安装"
                            },
                        )
                    }
                } else {
                    Button(onClick = {
                        state.dismissUpdate()
                        context.startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(update.releaseUrl)))
                    }) { AppText("打开发布页") }
                }
            },
            dismissButton = {
                TextButton(
                    onClick = {
                        if (state.updateDownloading) state.cancelUpdateDownload()
                        else state.dismissUpdate()
                    },
                ) { AppText(if (state.updateDownloading) "取消下载" else "稍后") }
            },
        )
    }
    val importing = state.importPreview
    if (importing != null) {
        var sections by remember(importing) { mutableStateOf(emptySet<RestoreSection>()) }
        val needsStop = state.restoreNeedsStop(sections)
        val choices = listOf(
            RestoreSection.ISOLATION to "隔离规则与模板 · ${importing.rulesCount} 个应用 · ${importing.folderTemplatesCount} 个模板",
            RestoreSection.EXPORT to "文件导出 · ${importing.exportConfig.rulesCount} 条规则",
            RestoreSection.MONITOR to "文件监视 · ${importing.monitorConfig.rootsCount} 个目录及筛选条件",
        ) + if (importing.hasSettings()) listOf(
            RestoreSection.NOTIFICATIONS to "新应用自动配置",
            RestoreSection.STARTUP to "开机启动与服务恢复",
            RestoreSection.SETTINGS to "界面、更新与 FuseFixer 设置",
        ) else emptyList()
        AlertDialog(
            onDismissRequest = { state.cancelImport() },
            title = { AppText("选择要恢复的配置") },
            text = {
                Column(Modifier.heightIn(max = 420.dp).verticalScroll(rememberScrollState())) {
                    AppText("所选项目会替换 Android 用户 ${state.userId} 的对应配置。应用按包名匹配，隔离规则在应用重启后生效。")
                    for ((section, label) in choices) ToggleLine(label, section in sections) {
                        sections = if (it) sections + section else sections - section
                    }
                    if (RestoreSection.STARTUP in sections) AppText("下次开机时使用本次恢复后保留的导出和监视配置。")
                    if (state.importSkipped > 0) AppText("有 ${state.importSkipped} 项对应的应用未安装，将跳过。", color = MaterialTheme.colorScheme.error)
                    if (needsStop) AppText("请先停止受影响的导出或监视服务。", color = MaterialTheme.colorScheme.error)
                }
            },
            confirmButton = {
                Button(
                    onClick = { state.restoreBackup(sections) },
                    enabled = state.connected && !state.busy && !needsStop && sections.isNotEmpty(),
                ) { AppText("确认恢复") }
            },
            dismissButton = { TextButton(onClick = { state.cancelImport() }) { AppText("取消") } },
        )
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun Overview(
    state: ManagerState,
    openApps: () -> Unit,
    openApp: (ManagedApp) -> Unit,
    openMonitor: () -> Unit,
    files: () -> Unit,
    space: () -> Unit,
    exports: () -> Unit,
    library: () -> Unit,
) {
    var countHelp by remember { mutableStateOf(false) }
    val palette = LocalStatusPalette.current
    val enabledRules = state.rules.rulesList.count { !it.disabled }
    val isolatedProcesses = state.runtime.processesList.count { it.isolated }
    val moduleReady = state.connected && state.rules.moduleInstalled && !state.rules.moduleDisabled
    val heroBg = when {
        !state.connected -> MaterialTheme.colorScheme.surface
        moduleReady -> palette.successContainer.copy(alpha = 0.35f)
        else -> palette.warningContainer.copy(alpha = 0.45f)
    }
    val activeApps = remember(state.runtime.processesList, state.apps, state.otherUserApps) {
        val allApps = state.apps + state.otherUserApps
        state.runtime.processesList
            .distinctBy { it.packageName to (it.uid / 100000) }
            .mapNotNull { proc ->
                val matched = allApps.firstOrNull { it.packageName == proc.packageName && it.uid / 100000 == proc.uid / 100000 }
                if (matched != null) matched to proc.isolated else null
            }
            .sortedByDescending { it.second }
            .take(4)
    }

    Page {
        item {
            SectionCard(containerColor = heroBg) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(12.dp),
                ) {
                    IconBadge(
                        icon = if (state.connected) "shield" else "shield_off",
                        tint = when {
                            !state.connected -> MaterialTheme.colorScheme.onSurfaceVariant
                            moduleReady -> palette.onSuccessContainer
                            else -> palette.onWarningContainer
                        },
                        containerColor = when {
                            !state.connected -> MaterialTheme.colorScheme.surfaceContainerHigh
                            moduleReady -> palette.successContainer
                            else -> palette.warningContainer
                        },
                        size = 46.dp,
                        iconSize = 24.dp,
                    )
                    Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
                        AppText(
                            if (state.connected) "隔离服务运行中" else "服务未连接",
                            style = MaterialTheme.typography.titleMedium,
                            fontWeight = FontWeight.Bold,
                        )
                        AppText(
                            when {
                                !state.connected -> "请授权 root 后连接服务，或开启开机启动"
                                moduleReady -> "Zygisk 模块已就绪 · 启动前自动隔离"
                                else -> "Root 兼容模式 · 应用启动后自动接管"
                            },
                            style = MaterialTheme.typography.bodySmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                    if (state.connected) {
                        StatusPill("运行中", PillTone.SUCCESS, leadingDot = true)
                    } else {
                        Button(
                            onClick = { state.connect() },
                            enabled = !state.busy,
                            shape = RoundedCornerShape(999.dp),
                            contentPadding = PaddingValues(horizontal = 16.dp, vertical = 8.dp),
                        ) {
                            AppText("连接", maxLines = 1)
                        }
                    }
                }

                FlowRow(
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    StatusPill(
                        text = if (state.connected) "服务 ${state.daemonVersion}" else "服务离线",
                        tone = if (state.connected) PillTone.SUCCESS else PillTone.NEUTRAL,
                        leadingDot = true,
                    )
                    if (state.connected) {
                        StatusPill(
                            text = when {
                                !state.rules.moduleInstalled -> "未装模块"
                                state.rules.moduleDisabled -> "模块已停用"
                                else -> "模块 ${state.rules.moduleVersion.trim()}"
                            },
                            tone = if (moduleReady) PillTone.INFO else PillTone.WARNING,
                        )
                        if (state.ping != "尚未检测") {
                            StatusPill(state.ping, PillTone.NEUTRAL)
                        }
                    }
                }

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    MetricBlock(
                        label = "累计隔离",
                        value = when {
                            !state.connected -> "—"
                            !state.runtime.hasSuccessfulIsolations() -> "未知"
                            else -> java.text.NumberFormat.getIntegerInstance().format(state.runtime.successfulIsolations)
                        },
                        modifier = Modifier.weight(1f).clickable { countHelp = true },
                        highlight = state.connected,
                    )
                    MetricBlock(
                        label = "已启用规则",
                        value = if (state.connected) "$enabledRules" else "—",
                        modifier = Modifier.weight(1f).clickable(onClick = openApps),
                    )
                    MetricBlock(
                        label = "已隔离进程",
                        value = if (state.connected) "$isolatedProcesses" else "—",
                        modifier = Modifier.weight(1f).clickable(onClick = openApps),
                    )
                }
            }
        }

        item {
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                val exportRunning = state.connected && state.exporter.metrics.running
                val canToggleExport = state.connected && !state.busy && (exportRunning || state.local.exportConfig.rulesCount > 0)
                SectionCard(
                    modifier = Modifier.weight(1f),
                    onClick = exports,
                    contentPadding = PaddingValues(14.dp),
                ) {
                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                        IconBadge("export", tint = MaterialTheme.colorScheme.tertiary, containerColor = MaterialTheme.colorScheme.tertiaryContainer, size = 34.dp, iconSize = 18.dp)
                        Switch(
                            checked = exportRunning,
                            onCheckedChange = { state.toggleExport() },
                            enabled = canToggleExport,
                        )
                    }
                    AppText("文件导出", style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.SemiBold)
                    AppText(
                        if (state.connected && exportRunning) "已导出 ${state.exporter.metrics.exportsSucceeded} 项"
                        else "${state.local.exportConfig.rulesCount} 条导出规则",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                }

                val monitorRunning = state.connected && state.monitor.metrics.running
                val monitorAvailable = monitorUnavailableReason(state.connected, state.rules.moduleInstalled, state.rules.moduleDisabled) == null
                SectionCard(
                    modifier = Modifier.weight(1f),
                    onClick = openMonitor,
                    contentPadding = PaddingValues(14.dp),
                ) {
                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                        IconBadge("monitor", tint = MaterialTheme.colorScheme.secondary, containerColor = MaterialTheme.colorScheme.secondaryContainer, size = 34.dp, iconSize = 18.dp)
                        Switch(
                            checked = monitorRunning,
                            onCheckedChange = { if (monitorRunning) state.stopMonitor() else state.startDefaultMonitor() },
                            enabled = state.connected && !state.busy && (monitorRunning || monitorAvailable),
                        )
                    }
                    AppText("文件监视", style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.SemiBold)
                    AppText(
                        if (state.connected) "保留 ${state.monitor.metrics.retainedRecords} 条记录"
                        else "点击查看监视页面",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                    )
                }
            }
        }

        if (state.connected && activeApps.isNotEmpty()) {
            item {
                SectionCard(contentPadding = PaddingValues(horizontal = 14.dp, vertical = 12.dp)) {
                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                        AppText("运行中应用", style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.SemiBold)
                        TextButton(onClick = openApps, contentPadding = PaddingValues(horizontal = 8.dp, vertical = 0.dp)) {
                            AppText("查看全部", style = MaterialTheme.typography.labelMedium)
                        }
                    }
                    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                        for ((activeApp, isIsolated) in activeApps) {
                            Row(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .clip(RoundedCornerShape(12.dp))
                                    .clickable { openApp(activeApp) }
                                    .padding(vertical = 4.dp, horizontal = 2.dp),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(10.dp),
                            ) {
                                AppIcon(activeApp, 34.dp)
                                Column(Modifier.weight(1f)) {
                                    AppText(activeApp.name, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                    AppText(activeApp.packageName, style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                }
                                StatusPill(
                                    if (isIsolated) "已隔离" else "未隔离",
                                    if (isIsolated) PillTone.SUCCESS else PillTone.NEUTRAL,
                                    leadingDot = true,
                                )
                            }
                        }
                    }
                }
            }
        }

        item {
            AppText(
                "快捷工具",
                style = MaterialTheme.typography.titleSmall,
                fontWeight = FontWeight.SemiBold,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 4.dp, vertical = 2.dp),
            )
        }

        item {
            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    ToolGridCard("files", "公共文件", "浏览共享存储目录", MaterialTheme.colorScheme.primary, MaterialTheme.colorScheme.primaryContainer, Modifier.weight(1f), files)
                    ToolGridCard("space", "空间管理", "统计各应用占用", MaterialTheme.colorScheme.tertiary, MaterialTheme.colorScheme.tertiaryContainer, Modifier.weight(1f), space)
                }
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    ToolGridCard("template", "目录模板", "管理常用目录组合", MaterialTheme.colorScheme.primary, palette.infoContainer, Modifier.weight(1f), library)
                    ToolGridCard("export", "导出规则", "管理自动导出映射", MaterialTheme.colorScheme.secondary, MaterialTheme.colorScheme.secondaryContainer, Modifier.weight(1f), exports)
                }
            }
        }
    }

    if (countHelp) AlertDialog(
        onDismissRequest = { countHelp = false },
        title = { AppText("成功隔离次数") },
        text = { AppText("所有用户累计，每次成功隔离一个应用进程计一次，包含自动恢复隔离挂载。失败、回滚、开启规则或刷新页面不计入。次数保存在本地，重启后保留；旧版本未保存的次数无法补算。更新配套模块后需重启，自动隔离才会使用新版计数。") },
        confirmButton = { TextButton(onClick = { countHelp = false }) { AppText("知道了") } },
    )
}

@Composable
private fun ToolGridCard(
    icon: String,
    title: String,
    subtitle: String,
    tint: Color,
    container: Color,
    modifier: Modifier = Modifier,
    onClick: () -> Unit,
) {
    SectionCard(modifier = modifier, onClick = onClick, contentPadding = PaddingValues(14.dp)) {
        IconBadge(icon, tint = tint, containerColor = container, size = 38.dp, iconSize = 20.dp)
        Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
            AppText(title, style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
            AppText(subtitle, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 2, overflow = TextOverflow.Ellipsis)
        }
    }
}

internal data class AppFilterOptions(
    val query: String = "",
    val sourceFilter: Int = 0, // 0=user (+ configured system), 1=system only, 2=all
    val isolationFilter: Int = 0, // 0=all, 1=enabled, 2=unisolated
    val runningOnly: Boolean = false,
    val storageOnly: Boolean = false,
    val sortMode: Int = 0, // 0=isolated first, 1=name A-Z, 2=running first
    val sortDescending: Boolean = false,
)

internal fun matchesAppQuery(app: ManagedApp, rawQuery: String): Boolean {
    val trimmed = rawQuery.trim()
    if (trimmed.isEmpty()) return true
    val tokens = trimmed.split(Regex("\\s+")).filter { it.isNotEmpty() }
    return tokens.all { token ->
        app.name.contains(token, ignoreCase = true) ||
            app.packageName.contains(token, ignoreCase = true)
    }
}

internal fun filterAndSortApps(
    apps: List<ManagedApp>,
    options: AppFilterOptions,
    ruleProvider: (ManagedApp) -> ManagerRule?,
    isRunning: (ManagedApp) -> Boolean,
): List<ManagedApp> {
    val filtered = apps.filter { app ->
        val rule = ruleProvider(app)
        val enabled = rule != null && !rule.disabled
        val matchesSource = when (options.sourceFilter) {
            1 -> app.system
            2 -> true
            else -> !app.system || rule != null
        }
        val matchesIsolation = when (options.isolationFilter) {
            1 -> enabled
            2 -> !enabled
            else -> true
        }
        matchesSource &&
            matchesIsolation &&
            (!options.runningOnly || isRunning(app)) &&
            (!options.storageOnly || app.requestsStorage) &&
            matchesAppQuery(app, options.query)
    }
    val sorted = when (options.sortMode) {
        1 -> filtered.sortedWith(compareBy<ManagedApp> { it.name.lowercase() }.thenBy { it.packageName })
        2 -> filtered.sortedWith(
            compareByDescending<ManagedApp> { isRunning(it) }
                .thenByDescending { val r = ruleProvider(it); r != null && !r.disabled }
                .thenBy { it.name.lowercase() },
        )
        else -> filtered.sortedWith(
            compareByDescending<ManagedApp> { val r = ruleProvider(it); r != null && !r.disabled }
                .thenByDescending { isRunning(it) }
                .thenBy { it.system }
                .thenBy { it.name.lowercase() },
        )
    }
    return if (options.sortDescending) sorted.asReversed() else sorted
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun Applications(
    state: ManagerState,
    library: () -> Unit,
    openFiles: (ManagedApp) -> Unit,
    select: (ManagedApp) -> Unit,
) {
    var editing by remember { mutableStateOf<Pair<ManagedApp, String>?>(null) }
    var quickMenu by remember { mutableStateOf("") }
    var sourceMenu by remember { mutableStateOf(false) }
    var statusMenu by remember { mutableStateOf(false) }
    var sortMenu by remember { mutableStateOf(false) }
    var moreMenu by remember { mutableStateOf(false) }
    var query by rememberSaveable { mutableStateOf("") }
    var sourceFilter by rememberSaveable { mutableStateOf(0) } // 0=user(+configured), 1=system only, 2=all
    var isolationFilter by rememberSaveable { mutableStateOf(0) } // 0=all, 1=enabled, 2=unisolated
    var runningOnly by rememberSaveable { mutableStateOf(false) }
    var storageOnly by rememberSaveable { mutableStateOf(false) }
    var sortMode by rememberSaveable { mutableStateOf(0) } // 0=isolated first, 1=name, 2=running first
    var sortDescending by rememberSaveable { mutableStateOf(false) }
    var batchMode by rememberSaveable { mutableStateOf(false) }
    var selectedPackages by rememberSaveable { mutableStateOf(emptyList<String>()) }
    var batchTemplateDialog by remember { mutableStateOf(false) }
    var pendingLinkedIsolation by remember { mutableStateOf<PendingRelatedIsolation?>(null) }
    val options = remember(query, sourceFilter, isolationFilter, runningOnly, storageOnly, sortMode, sortDescending) {
        AppFilterOptions(query, sourceFilter, isolationFilter, runningOnly, storageOnly, sortMode, sortDescending)
    }
    val scopeApps = remember(state.displayedApps, state.rules, sourceFilter) {
        state.displayedApps.filter { app ->
            when (sourceFilter) {
                1 -> app.system
                2 -> true
                else -> !app.system || state.ruleFor(app) != null
            }
        }
    }
    val isolatedCount = remember(scopeApps, state.rules) {
        scopeApps.count { val r = state.ruleFor(it); r != null && !r.disabled }
    }
    val unisolatedCount = scopeApps.size - isolatedCount
    val runningCount = remember(scopeApps, state.rules) {
        scopeApps.count { state.processes(it).isNotEmpty() }
    }
    val filtered = remember(state.displayedApps, state.rules, options) {
        filterAndSortApps(
            apps = state.displayedApps,
            options = options,
            ruleProvider = { state.ruleFor(it) },
            isRunning = { state.processes(it).isNotEmpty() },
        )
    }
    val moreFilterCount = (if (runningOnly) 1 else 0) +
        (if (storageOnly) 1 else 0) +
        (if (state.appListUserId != state.userId) 1 else 0)
    val hasActiveFilter = query.isNotBlank() || sourceFilter != 0 || isolationFilter != 0 || sortMode != 0 || sortDescending || moreFilterCount > 0
    val selectedSet = selectedPackages.toSet()
    val selectableFiltered = filtered.filter { it.uid % 100000 in 10000..19999 }
    val selectedApps = state.displayedApps.filter { it.packageName in selectedSet && it.uid % 100000 in 10000..19999 }
    val listState = rememberLazyListState()
    val coroutineScope = rememberCoroutineScope()
    val showScrollTop by remember { derivedStateOf { listState.firstVisibleItemIndex > 3 } }
    val filterKey = "$sourceFilter|$isolationFilter|$runningOnly|$storageOnly|$sortMode|$sortDescending|${query.trim()}"
    var lastFilterKey by rememberSaveable { mutableStateOf(filterKey) }
    LaunchedEffect(filterKey) {
        if (lastFilterKey != filterKey) {
            lastFilterKey = filterKey
            if (listState.firstVisibleItemIndex > 0) {
                listState.scrollToItem(0)
            }
        }
    }

    Box(Modifier.fillMaxSize()) {
    Page(listState = listState) {
        item {
            Row(
                modifier = Modifier.fillMaxWidth(),
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(8.dp),
            ) {
                OutlinedTextField(
                    value = query,
                    onValueChange = { query = it },
                    modifier = Modifier.weight(1f),
                    placeholder = { AppText("搜索应用名称或包名") },
                    singleLine = true,
                    leadingIcon = { Glyph("search", null) },
                    trailingIcon = {
                        if (query.isNotEmpty()) {
                            IconButton(onClick = { query = "" }) { Glyph("close", "清除") }
                        }
                    },
                    shape = RoundedCornerShape(28.dp),
                )
                FilterChip(
                    selected = batchMode,
                    onClick = {
                        batchMode = !batchMode
                        if (!batchMode) selectedPackages = emptyList()
                    },
                    enabled = state.connected && !state.busy,
                    label = { AppText(if (batchMode) "退出批量" else "批量") },
                )
            }
        }

        if (batchMode) {
            item {
                SectionCard(
                    containerColor = MaterialTheme.colorScheme.secondaryContainer.copy(alpha = 0.45f),
                    contentPadding = PaddingValues(horizontal = 14.dp, vertical = 10.dp),
                ) {
                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                        AppText("已选 ${selectedApps.size} 个应用", style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.SemiBold)
                        Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                            TextButton(
                                onClick = {
                                    val allIds = selectableFiltered.map(ManagedApp::packageName)
                                    selectedPackages = if (allIds.isNotEmpty() && allIds.all { it in selectedSet }) emptyList() else allIds
                                },
                                contentPadding = PaddingValues(horizontal = 8.dp, vertical = 0.dp),
                            ) { AppText(if (selectableFiltered.isNotEmpty() && selectableFiltered.all { it.packageName in selectedSet }) "取消全选" else "全选当前") }
                        }
                    }
                    Row(
                        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        Button(
                            onClick = {
                                state.batchSetIsolation(selectedApps, true)
                                selectedPackages = emptyList()
                                batchMode = false
                            },
                            enabled = selectedApps.isNotEmpty() && !state.busy,
                            contentPadding = PaddingValues(horizontal = 12.dp, vertical = 6.dp),
                        ) { AppText("开启隔离") }
                        OutlinedButton(
                            onClick = {
                                state.batchSetIsolation(selectedApps, false)
                                selectedPackages = emptyList()
                                batchMode = false
                            },
                            enabled = selectedApps.isNotEmpty() && !state.busy,
                            contentPadding = PaddingValues(horizontal = 12.dp, vertical = 6.dp),
                        ) { AppText("关闭隔离") }
                        OutlinedButton(
                            onClick = { batchTemplateDialog = true },
                            enabled = selectedApps.isNotEmpty() && !state.busy,
                            contentPadding = PaddingValues(horizontal = 12.dp, vertical = 6.dp),
                        ) { AppText("套用模板") }
                    }
                }
            }
        }

        item {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                FlowRow(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    Box {
                        val sourceLabel = when (sourceFilter) {
                            1 -> "仅系统 ▾"
                            2 -> "全部应用 ▾"
                            else -> "用户应用 ▾"
                        }
                        FilterChip(
                            selected = sourceFilter != 0,
                            onClick = { sourceMenu = true },
                            label = { AppText(sourceLabel) },
                        )
                        DropdownMenu(expanded = sourceMenu, onDismissRequest = { sourceMenu = false }) {
                            DropdownMenuItem(text = { AppText("用户应用" + if (sourceFilter == 0) " ✓" else "") }, onClick = { sourceFilter = 0; sourceMenu = false })
                            DropdownMenuItem(text = { AppText("仅系统应用" + if (sourceFilter == 1) " ✓" else "") }, onClick = { sourceFilter = 1; sourceMenu = false })
                            DropdownMenuItem(text = { AppText("全部应用" + if (sourceFilter == 2) " ✓" else "") }, onClick = { sourceFilter = 2; sourceMenu = false })
                        }
                    }
                    Box {
                        val statusLabel = when (isolationFilter) {
                            1 -> "已隔离 ($isolatedCount) ▾"
                            2 -> "未隔离 ($unisolatedCount) ▾"
                            else -> "状态：全部 ▾"
                        }
                        FilterChip(
                            selected = isolationFilter != 0,
                            onClick = { statusMenu = true },
                            label = { AppText(statusLabel) },
                        )
                        DropdownMenu(expanded = statusMenu, onDismissRequest = { statusMenu = false }) {
                            DropdownMenuItem(text = { AppText("全部状态 (${scopeApps.size})" + if (isolationFilter == 0) " ✓" else "") }, onClick = { isolationFilter = 0; statusMenu = false })
                            DropdownMenuItem(text = { AppText("已隔离 ($isolatedCount)" + if (isolationFilter == 1) " ✓" else "") }, onClick = { isolationFilter = 1; statusMenu = false })
                            DropdownMenuItem(text = { AppText("未隔离 ($unisolatedCount)" + if (isolationFilter == 2) " ✓" else "") }, onClick = { isolationFilter = 2; statusMenu = false })
                        }
                    }
                    Box {
                        val sortBase = when (sortMode) {
                            1 -> "名称"
                            2 -> "运行中"
                            else -> "排序"
                        }
                        val sortLabel = if (sortDescending) "$sortBase ↓ ▾" else "$sortBase ▾"
                        FilterChip(
                            selected = sortMode != 0 || sortDescending,
                            onClick = { sortMenu = true },
                            label = { AppText(sortLabel) },
                        )
                        DropdownMenu(expanded = sortMenu, onDismissRequest = { sortMenu = false }) {
                            DropdownMenuItem(text = { AppText("默认（已隔离优先）" + if (sortMode == 0) " ✓" else "") }, onClick = { sortMode = 0; sortMenu = false })
                            DropdownMenuItem(text = { AppText("按应用名称" + if (sortMode == 1) " ✓" else "") }, onClick = { sortMode = 1; sortMenu = false })
                            DropdownMenuItem(text = { AppText("按运行中优先" + if (sortMode == 2) " ✓" else "") }, onClick = { sortMode = 2; sortMenu = false })
                            HorizontalDivider()
                            DropdownMenuItem(text = { AppText("正序" + if (!sortDescending) " ✓" else "") }, onClick = { sortDescending = false; sortMenu = false })
                            DropdownMenuItem(text = { AppText("倒序" + if (sortDescending) " ✓" else "") }, onClick = { sortDescending = true; sortMenu = false })
                        }
                    }
                    Box {
                        FilterChip(
                            selected = moreFilterCount > 0,
                            onClick = { moreMenu = true },
                            label = { AppText(if (moreFilterCount > 0) "更多 ($moreFilterCount) ▾" else "更多 ▾") },
                        )
                        DropdownMenu(expanded = moreMenu, onDismissRequest = { moreMenu = false }) {
                            DropdownMenuItem(
                                text = { AppText("运行中 ($runningCount)" + if (runningOnly) " ✓" else "") },
                                onClick = { runningOnly = !runningOnly; moreMenu = false },
                            )
                            DropdownMenuItem(
                                text = { AppText("申请存储权限" + if (storageOnly) " ✓" else "") },
                                onClick = { storageOnly = !storageOnly; moreMenu = false },
                            )
                            if (state.appListUsers.size > 1 || state.appListUserId != state.userId) {
                                HorizontalDivider()
                                state.appListUsers.forEach { id ->
                                    DropdownMenuItem(
                                        text = { AppText("用户 $id" + if (id == state.appListUserId) " ✓" else "") },
                                        onClick = { moreMenu = false; state.chooseAppUser(id) },
                                        enabled = !state.busy,
                                    )
                                }
                                DropdownMenuItem(
                                    text = { AppText("刷新用户") },
                                    onClick = { moreMenu = false; state.refreshAppUsers() },
                                    enabled = !state.busy,
                                )
                            }
                            HorizontalDivider()
                            DropdownMenuItem(
                                text = { AppText("模板库") },
                                onClick = { moreMenu = false; library() },
                            )
                        }
                    }
                }
            }
        }

        if (state.appListUserId != state.userId) {
            item {
                Info("正在管理用户 ${state.appListUserId}。仅在该用户安装的应用按真实 UID 保存规则。当前管理用户无法读取的名称和图标以包名显示。")
            }
        }

        item {
            Row(Modifier.fillMaxWidth().padding(horizontal = 4.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                AppText(
                    if (state.appsLoading) "正在读取已安装应用…" else "${filtered.size} 个应用 · 用户 ${state.appListUserId}",
                    style = MaterialTheme.typography.labelMedium,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                if (hasActiveFilter) {
                    TextButton(
                        onClick = {
                            query = ""
                            sourceFilter = 0
                            isolationFilter = 0
                            runningOnly = false
                            storageOnly = false
                            sortMode = 0
                            sortDescending = false
                            if (state.appListUserId != state.userId) state.chooseAppUser(state.userId)
                        },
                        contentPadding = PaddingValues(horizontal = 8.dp, vertical = 0.dp),
                    ) { AppText("重置筛选") }
                } else {
                    AppText(
                        if (batchMode) "点按勾选应用进行批量操作" else "点按进入详情 · 开关即时保存",
                        style = MaterialTheme.typography.labelSmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                }
            }
        }

        if (state.appsLoading) {
            item {
                Box(Modifier.fillMaxWidth().padding(32.dp), contentAlignment = Alignment.Center) {
                    CircularProgressIndicator()
                }
            }
        }

        if (!state.appsLoading && filtered.isEmpty()) {
            item { EmptyState("没有符合条件的应用", "尝试清空搜索词或调整上方筛选条件。", icon = "apps") }
        }

        items(filtered, key = { it.packageName }) { app ->
            val rule = state.ruleFor(app)
            val supported = app.uid % 100000 in 10000..19999
            val (statusLabel, tone) = appStatusBadge(state, app)
            val summary = appRuleSummary(rule)
            val checked = app.packageName in selectedSet
            SectionCard(
                onClick = {
                    if (batchMode) {
                        if (supported) {
                            selectedPackages = if (checked) selectedPackages - app.packageName else selectedPackages + app.packageName
                        }
                    } else {
                        select(app)
                    }
                },
                containerColor = if (batchMode && checked) MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.28f) else MaterialTheme.colorScheme.surface,
                contentPadding = PaddingValues(horizontal = 14.dp, vertical = 10.dp),
            ) {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                ) {
                    if (batchMode) {
                        Checkbox(
                            checked = checked,
                            onCheckedChange = {
                                if (supported) {
                                    selectedPackages = if (it) selectedPackages + app.packageName else selectedPackages - app.packageName
                                }
                            },
                            enabled = supported,
                        )
                    }
                    AppIcon(app)
                    Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                        AppText(
                            app.name,
                            style = MaterialTheme.typography.titleSmall,
                            fontWeight = FontWeight.SemiBold,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                            StatusPill(statusLabel, tone)
                            AppText(
                                if (query.isNotEmpty()) app.packageName else summary,
                                modifier = Modifier.weight(1f),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                        }
                    }
                    if (!batchMode) {
                        Switch(
                            checked = rule != null && !rule.disabled,
                            onCheckedChange = { enable ->
                                val related = findRelatedAppsForIsolation(app, state.displayedApps, state.rules.rulesList)
                                if (enable && (app.system || related.isNotEmpty())) {
                                    pendingLinkedIsolation = PendingRelatedIsolation(app, related, enabling = true)
                                } else if (!enable) {
                                    val isolatedRelated = related.filter { cand ->
                                        val r = state.ruleFor(cand.app)
                                        r != null && !r.disabled
                                    }
                                    if (isolatedRelated.isNotEmpty()) {
                                        pendingLinkedIsolation = PendingRelatedIsolation(app, isolatedRelated, enabling = false)
                                    } else {
                                        state.saveApp(
                                            app,
                                            false,
                                            rule?.policy?.let { p -> if (p.templateIdsCount > 0) p.directWhitelistDirsList else p.whitelistDirsList }
                                                ?: emptyList(),
                                        )
                                    }
                                } else {
                                    state.saveApp(
                                        app,
                                        true,
                                        rule?.policy?.let { p -> if (p.templateIdsCount > 0) p.directWhitelistDirsList else p.whitelistDirsList }
                                            ?: emptyList(),
                                    )
                                }
                            },
                            enabled = state.connected && supported && !state.busy,
                        )
                        Box {
                            IconButton(
                                onClick = { quickMenu = app.packageName },
                                enabled = state.connected && supported && !state.busy,
                            ) {
                                Glyph("more", "${app.packageName} 快捷配置")
                            }
                            DropdownMenu(expanded = quickMenu == app.packageName, onDismissRequest = { quickMenu = "" }) {
                                for ((key, label) in listOf("directories" to "目录", "templates" to "模板", "sharing" to "共享")) {
                                    DropdownMenuItem(
                                        text = { AppText(label) },
                                        onClick = { quickMenu = ""; editing = app to key },
                                        modifier = Modifier.semantics { contentDescription = "${app.packageName} $label" },
                                    )
                                }
                                HorizontalDivider()
                                DropdownMenuItem(
                                    text = { AppText("隔离文件") },
                                    onClick = { quickMenu = ""; openFiles(app) },
                                )
                                DropdownMenuItem(
                                    text = { AppText("停止应用") },
                                    onClick = { quickMenu = ""; state.forceStopApp(app) },
                                )
                            }
                        }
                    }
                }
            }
        }
    }

    if (batchTemplateDialog) {
        var chosenTemplates by remember { mutableStateOf(emptySet<String>()) }
        var enableAlso by remember { mutableStateOf(true) }
        val templates = state.local.folderTemplatesList
        AlertDialog(
            onDismissRequest = { batchTemplateDialog = false },
            title = { AppText("为 ${selectedApps.size} 个应用套用模板") },
            text = {
                Column(Modifier.heightIn(max = 380.dp).verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    if (templates.isEmpty()) {
                        AppText("尚未创建任何目录模板，请先在「模板库」中添加模板。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    } else {
                        for (template in templates) {
                            val selected = template.id in chosenTemplates
                            Row(
                                modifier = Modifier
                                    .fillMaxWidth()
                                    .clip(RoundedCornerShape(10.dp))
                                    .clickable { chosenTemplates = if (selected) chosenTemplates - template.id else chosenTemplates + template.id }
                                    .padding(vertical = 4.dp),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(8.dp),
                            ) {
                                Checkbox(checked = selected, onCheckedChange = {
                                    chosenTemplates = if (it) chosenTemplates + template.id else chosenTemplates - template.id
                                })
                                Column(Modifier.weight(1f)) {
                                    AppText(template.title, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium)
                                    AppText(template.whitelistDirsList.joinToString("、"), style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                }
                            }
                        }
                        HorizontalDivider()
                        Row(
                            modifier = Modifier.fillMaxWidth().clickable { enableAlso = !enableAlso },
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                        ) {
                            Checkbox(checked = enableAlso, onCheckedChange = { enableAlso = it })
                            AppText("同时开启存储隔离", style = MaterialTheme.typography.bodyMedium)
                        }
                    }
                }
            },
            confirmButton = {
                TextButton(
                    onClick = {
                        batchTemplateDialog = false
                        state.batchApplyTemplates(selectedApps, chosenTemplates, enableAlso)
                        selectedPackages = emptyList()
                        batchMode = false
                    },
                    enabled = chosenTemplates.isNotEmpty() && !state.busy,
                ) { AppText("套用") }
            },
            dismissButton = {
                Row {
                    if (templates.isEmpty()) {
                        TextButton(onClick = { batchTemplateDialog = false; library() }) { AppText("去创建模板") }
                    }
                    TextButton(onClick = { batchTemplateDialog = false }) { AppText("取消") }
                }
            },
        )
    }

    pendingLinkedIsolation?.let { pending ->
        RelatedIsolationDialog(
            state = state,
            target = pending.target,
            candidates = pending.candidates,
            enabling = pending.enabling,
            onDismiss = { pendingLinkedIsolation = null },
        )
    }

    editing?.let { (app, editor) ->
        when (editor) {
            "directories" -> AppDirectoryPicker(state, app) { editing = null }
            "templates" -> AppTemplatePicker(state, app) { editing = null }
            "sharing" -> AppSharingEditor(state, app) { editing = null }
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
            Glyph("arrow_up", "回到顶部")
        }
    }
    }
}

private fun appStatusBadge(state: ManagerState, app: ManagedApp): Pair<String, PillTone> {
    if (!state.connected) return "未连接" to PillTone.NEUTRAL
    val rule = state.ruleFor(app)
    val processes = state.processes(app)
    return when {
        processes.any { it.isolated } -> "已隔离" to PillTone.SUCCESS
        rule != null && rule.uid != app.uid -> "UID 已变化" to PillTone.DANGER
        rule?.disabled == true -> "已关闭" to PillTone.NEUTRAL
        rule != null && processes.isEmpty() -> "已配置" to PillTone.INFO
        rule != null -> "未隔离" to PillTone.WARNING
        app.uid % 100000 !in 10000..19999 -> "核心进程" to PillTone.NEUTRAL
        else -> "未配置" to PillTone.NEUTRAL
    }
}

private fun appRuleSummary(rule: ManagerRule?): String {
    if (rule == null) return "未配置自动隔离"
    val p = rule.policy
    val parts = buildList {
        if (p.whitelistDirsCount > 0) add("${p.whitelistDirsCount} 个目录")
        if (p.templateIdsCount > 0) add("${p.templateIdsCount} 个模板")
        if (p.sharedFoldersCount > 0) add("${p.sharedFoldersCount} 个共享")
        if (p.readonlyDirsCount > 0) add("${p.readonlyDirsCount} 个只读")
        if (p.pathMappingsCount > 0) add("${p.pathMappingsCount} 条映射")
    }
    return if (parts.isEmpty()) "不开放公共目录" else parts.joinToString(" · ")
}

@Composable
private fun AppIcon(app: ManagedApp, size: androidx.compose.ui.unit.Dp = 44.dp) {
    if (app.icon != null) {
        Image(app.icon, null, Modifier.size(size).clip(RoundedCornerShape(12.dp)))
    } else {
        Box(
            Modifier.size(size).background(MaterialTheme.colorScheme.surfaceContainerHigh, RoundedCornerShape(12.dp)),
            contentAlignment = Alignment.Center,
        ) { Glyph("apps", null, tint = MaterialTheme.colorScheme.onSurfaceVariant) }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun AppDetails(state: ManagerState, app: ManagedApp, files: () -> Unit) {
    val rule = state.ruleFor(app)
    val enabled = rule != null && !rule.disabled
    val current = state.policyFor(app)
    val currentIds = current.templateIdsList.toSet()
    var directories by rememberSaveable(app.packageName, rule) {
        mutableStateOf(
            rule?.policy?.let {
                if (it.templateIdsCount > 0) it.directWhitelistDirsList else it.whitelistDirsList
            }?.joinToString("\n") ?: "",
        )
    }
    var fullEditor by remember { mutableStateOf(false) }
    var pickingDirectory by remember { mutableStateOf(false) }
    var choosingTemplates by remember { mutableStateOf(false) }
    var sharing by remember { mutableStateOf(false) }
    var manual by remember { mutableStateOf(false) }
    var pendingLinkedIsolation by remember { mutableStateOf<PendingRelatedIsolation?>(null) }
    var viewingSharedUidApps by remember { mutableStateOf(false) }
    val sharedUidOthers = remember(app, state.apps, state.otherUserApps) {
        val pool = if (app.uid / 100000 == state.userId) state.apps else state.otherUserApps
        pool.filter { it.uid == app.uid && it.packageName != app.packageName }.sortedBy { it.name.lowercase() }
    }
    val validation = runCatching { ManagerValidation.whitelist(directories) }
    val context = LocalContext.current
    val (statusText, statusTone) = appStatusBadge(state, app)
    val locationLabel = storageLocations.firstOrNull { it.first == current.storageLocation }?.second ?: "模块管理目录"

    if (fullEditor) AppPolicyEditor(state, app) { fullEditor = false }

    Page {
        val directDirs = if (current.templateIdsCount > 0) current.directWhitelistDirsList else current.whitelistDirsList
        val templateProvidedDirs = current.whitelistDirsList.filterNot { it in directDirs }.toSet()
        val runningProcs = state.processes(app)

        item {
            SectionCard {
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(12.dp),
                ) {
                    AppIcon(app, 52.dp)
                    Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                        AppText(app.name, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.Bold)
                        FlowRow(horizontalArrangement = Arrangement.spacedBy(6.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                            StatusPill(statusText, statusTone, leadingDot = true)
                            StatusPill("UID ${app.uid}", PillTone.NEUTRAL)
                            StatusPill("用户 ${app.uid / 100000}", PillTone.NEUTRAL)
                        }
                    }
                    Switch(
                        checked = enabled,
                        onCheckedChange = { value ->
                            val related = findRelatedAppsForIsolation(app, state.displayedApps, state.rules.rulesList)
                            if (value && (app.system || related.isNotEmpty())) {
                                pendingLinkedIsolation = PendingRelatedIsolation(app, related, enabling = true)
                            } else if (!value) {
                                val isolatedRelated = related.filter { cand ->
                                    val r = state.ruleFor(cand.app)
                                    r != null && !r.disabled
                                }
                                if (isolatedRelated.isNotEmpty()) {
                                    pendingLinkedIsolation = PendingRelatedIsolation(app, isolatedRelated, enabling = false)
                                } else {
                                    state.saveApp(app, false, directDirs, currentIds)
                                }
                            } else {
                                state.saveApp(app, true, directDirs, currentIds)
                            }
                        },
                        enabled = state.connected && !state.busy && app.uid % 100000 in 10000..19999,
                    )
                }
                if (runningProcs.isNotEmpty()) {
                    HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        FlowRow(
                            modifier = Modifier.weight(1f),
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                            verticalArrangement = Arrangement.spacedBy(4.dp),
                        ) {
                            for (process in runningProcs) {
                                StatusPill(
                                    "PID ${process.pid} · ${if (process.isolated) "已隔离" else "未隔离"}",
                                    if (process.isolated) PillTone.SUCCESS else PillTone.WARNING,
                                    leadingDot = true,
                                )
                            }
                        }
                        OutlinedButton(
                            onClick = { state.forceStopApp(app) },
                            enabled = !state.busy,
                            contentPadding = PaddingValues(horizontal = 10.dp, vertical = 4.dp),
                        ) { AppText("停止应用", style = MaterialTheme.typography.labelMedium) }
                    }
                }
                if (rule != null && rule.uid != app.uid) {
                    Info("应用 UID 已变化（规则 ${rule.uid} ≠ 当前 ${app.uid}），请重新保存规则。", true)
                }
            }
        }

        if (sharedUidOthers.isNotEmpty()) {
            item {
                val groupName = app.sharedUserId.ifBlank { "UID ${app.uid}" }
                SectionCard(containerColor = MaterialTheme.colorScheme.surfaceContainerHigh) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.Top,
                        horizontalArrangement = Arrangement.spacedBy(12.dp),
                    ) {
                        Glyph(
                            "info",
                            null,
                            modifier = Modifier.padding(top = 2.dp).size(22.dp),
                            tint = MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                            AppText(
                                "此应用与其他 ${sharedUidOthers.size} 个应用（程序组 $groupName）共享相同的设置",
                                style = MaterialTheme.typography.titleSmall,
                                fontWeight = FontWeight.SemiBold,
                            )
                            AppText(
                                "如果您想隔离此应用，别忘了让您的配置适应所有这些应用。",
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                            OutlinedButton(
                                onClick = { viewingSharedUidApps = true },
                                shape = RoundedCornerShape(999.dp),
                                contentPadding = PaddingValues(horizontal = 16.dp, vertical = 6.dp),
                            ) {
                                AppText("查看相关应用")
                            }
                        }
                    }
                }
            }
        }

        item {
            SectionCard {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    AppText(
                        "可访问公共目录",
                        modifier = Modifier.weight(1f),
                        style = MaterialTheme.typography.titleMedium,
                        fontWeight = FontWeight.SemiBold,
                    )
                    StatusPill(locationLabel, PillTone.INFO)
                }
                AppText(
                    "点击直属目录右侧 × 可立即移除 · 重新打开目标应用后生效",
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )

                if (current.whitelistDirsCount == 0 && current.readonlyDirsCount == 0 && current.pathMappingsCount == 0) {
                    AppText("尚未开放任何公共目录（默认完全隔离）。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                } else {
                    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        for (dir in current.whitelistDirsList) {
                            val fromTemplate = dir in templateProvidedDirs
                            val tone = if (dir.startsWith("!")) PillTone.DANGER else PillTone.SUCCESS
                            if (fromTemplate) {
                                StatusPill(text = "$dir · 模板", tone = tone)
                            } else {
                                Surface(
                                    shape = RoundedCornerShape(999.dp),
                                    color = if (dir.startsWith("!")) LocalStatusPalette.current.dangerContainer else LocalStatusPalette.current.successContainer,
                                ) {
                                    Row(
                                        modifier = Modifier
                                            .clickable(enabled = state.connected && !state.busy && app.uid % 100000 in 10000..19999) {
                                                state.saveApp(app, enabled, directDirs.filterNot { it == dir }, currentIds)
                                            }
                                            .padding(start = 10.dp, end = 6.dp, top = 4.dp, bottom = 4.dp),
                                        verticalAlignment = Alignment.CenterVertically,
                                        horizontalArrangement = Arrangement.spacedBy(4.dp),
                                    ) {
                                        AppText(
                                            dir,
                                            style = MaterialTheme.typography.labelMedium,
                                            color = if (dir.startsWith("!")) LocalStatusPalette.current.onDangerContainer else LocalStatusPalette.current.onSuccessContainer,
                                        )
                                        Glyph(
                                            "close",
                                            "移除 $dir",
                                            modifier = Modifier.size(14.dp),
                                            tint = if (dir.startsWith("!")) LocalStatusPalette.current.onDangerContainer else LocalStatusPalette.current.onSuccessContainer,
                                        )
                                    }
                                }
                            }
                        }
                        for (dir in current.readonlyDirsList) {
                            StatusPill("只读: $dir", PillTone.WARNING)
                        }
                        for (mapping in current.pathMappingsList) {
                            StatusPill("${mapping.requestPath} → ${mapping.finalPath}", PillTone.INFO)
                        }
                    }
                }

                val templateNames = state.local.folderTemplatesList.filter { it.id in currentIds }.joinToString("、") { it.title }
                AppText(
                    "已套用模板：${templateNames.ifEmpty { "未使用模板" }}",
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )

                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                    Button(
                        onClick = {
                            if (state.connected && !state.busy) pickingDirectory = true
                            else state.notice = "请先连接服务"
                        },
                        modifier = Modifier.weight(1f),
                        enabled = state.connected && !state.busy,
                    ) { AppText("选择文件夹") }
                    OutlinedButton(
                        onClick = { choosingTemplates = true },
                        modifier = Modifier.weight(1f),
                        enabled = state.connected && !state.busy,
                    ) { AppText("目录模板") }
                }

                TextButton(onClick = { manual = !manual }) {
                    AppText(if (manual) "收起手动编辑" else "手动编辑路径（通配 / !排除）")
                }
                if (manual) {
                    OutlinedTextField(
                        value = directories,
                        onValueChange = { directories = it },
                        modifier = Modifier.fillMaxWidth(),
                        minLines = 2,
                        label = { AppText("目录路径，每行一个") },
                        supportingText = { AppText("支持 Pictures/*、Photo?.jpg；!Pictures/Private 排除") },
                        isError = validation.isFailure,
                    )
                    if (validation.isFailure) {
                        AppText(validation.exceptionOrNull()?.message ?: "目录无效", color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
                    }
                    Button(
                        onClick = { state.saveApp(app, enabled, validation.getOrDefault(emptyList()), currentIds); manual = false },
                        enabled = state.connected && !state.busy && validation.isSuccess && app.uid % 100000 in 10000..19999,
                        modifier = Modifier.fillMaxWidth(),
                    ) { AppText("保存手动路径") }
                }

                if (state.connected && (!state.rules.moduleInstalled || state.rules.moduleDisabled)) {
                    Info("媒体库与下载列表过滤需要 Zygisk 模块激活；当前未启用模块，仅文件目录隔离生效。", true)
                }
            }
        }

        item {
            SectionCard {
                Heading("扩展能力与文件")
                SettingsNavRow(
                    icon = "monitor",
                    title = "查看监视记录",
                    subtitle = "在文件监视页筛选此应用的全部读写记录",
                ) { state.openMonitorForApp(app) }
                HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
                SettingsNavRow(
                    icon = "share",
                    title = "跨应用共享目录",
                    subtitle = "允许读取或读写其他应用的指定隔离目录",
                    badge = if (current.sharedFoldersCount > 0) "${current.sharedFoldersCount} 个" else null,
                    badgeTone = PillTone.INFO,
                ) { sharing = true }
                HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
                SettingsNavRow(
                    icon = "files",
                    title = "隔离文件管理",
                    subtitle = "浏览私有目录、预览图片音乐及迁入数据",
                ) { files() }
                HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
                SettingsNavRow(
                    icon = "tune",
                    title = "高级规则与存储位置",
                    subtitle = "路径映射、只读目录、保存目录与兼容选项",
                ) { fullEditor = true }
            }
        }

        item {
            SectionCard {
                Heading("运行诊断与快捷操作")
                if (runningProcs.isEmpty()) {
                    AppText("应用当前未运行。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                }
                MagiskDenyListStatus(app.packageName)
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    OutlinedButton(
                        onClick = {
                            val intent = context.packageManager.getLaunchIntentForPackage(app.packageName)
                            if (intent == null) state.notice = "此应用没有主界面" else context.startActivity(intent)
                        },
                        enabled = app.uid / 100000 == state.userId,
                        modifier = Modifier.weight(1f),
                    ) { AppText("打开应用") }
                    OutlinedButton(
                        onClick = {
                            context.startActivity(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:${app.packageName}")))
                        },
                        enabled = app.uid / 100000 == state.userId,
                        modifier = Modifier.weight(1f),
                    ) { AppText("系统应用信息") }
                }
            }
        }
    }

    if (viewingSharedUidApps) {
        val groupName = app.sharedUserId.ifBlank { "UID ${app.uid}" }
        AlertDialog(
            onDismissRequest = { viewingSharedUidApps = false },
            title = { AppText("共享相同设置的应用") },
            text = {
                Column(Modifier.heightIn(max = 360.dp).verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                    AppText(
                        "程序组：$groupName（共 ${sharedUidOthers.size + 1} 个应用）",
                        style = MaterialTheme.typography.bodySmall,
                        color = MaterialTheme.colorScheme.onSurfaceVariant,
                    )
                    for (member in listOf(app) + sharedUidOthers) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(10.dp),
                        ) {
                            AppIcon(member, 34.dp)
                            Column(Modifier.weight(1f)) {
                                AppText(member.name, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                AppText(member.packageName, style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
                            }
                        }
                    }
                }
            },
            confirmButton = { TextButton(onClick = { viewingSharedUidApps = false }) { AppText("知道了") } },
        )
    }

    pendingLinkedIsolation?.let { pending ->
        RelatedIsolationDialog(
            state = state,
            target = pending.target,
            candidates = pending.candidates,
            enabling = pending.enabling,
            onDismiss = { pendingLinkedIsolation = null },
        )
    }

    if (choosingTemplates) AppTemplatePicker(state, app) { choosingTemplates = false }
    if (pickingDirectory) AppDirectoryPicker(state, app) { pickingDirectory = false }
    if (sharing) AppSharingEditor(state, app) { sharing = false }
}

private data class PendingRelatedIsolation(
    val target: ManagedApp,
    val candidates: List<RelatedIsolationCandidate>,
    val enabling: Boolean,
)

@Composable
private fun RelatedIsolationDialog(
    state: ManagerState,
    target: ManagedApp,
    candidates: List<RelatedIsolationCandidate>,
    enabling: Boolean,
    onDismiss: () -> Unit,
) {
    var chosen by remember(target.packageName, candidates, enabling) {
        mutableStateOf(
            candidates.filter { if (enabling) it.defaultChecked else true }
                .map { it.app.packageName }
                .toSet(),
        )
    }
    var syncConfig by remember(target.packageName, candidates, enabling) {
        mutableStateOf(true)
    }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = {
            AppText(
                when {
                    !enabling -> "取消关联应用隔离确认"
                    target.system -> "隔离系统应用确认"
                    else -> "关联应用隔离提示"
                },
            )
        },
        text = {
            Column(Modifier.heightIn(max = 380.dp).verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                AppText(
                    when {
                        !enabling -> "检测到「${target.name}」有以下已开启隔离的关联组件，取消隔离时建议全部一并取消："
                        target.system -> "「${target.name}」是系统应用。如果其他系统组件与它读写共同目录或共享 UID，只隔离其中一个可能导致读写失败或异常。请确认是否一并开启隔离："
                        else -> "检测到与「${target.name}」共享 UID 或读取共享目录的关联应用，建议一并确认："
                    },
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                if (candidates.isEmpty()) {
                    AppText("未检测到同组关联系统存储组件，仍建议同时放行必要的 Android 标准公共目录模板。", style = MaterialTheme.typography.bodySmall)
                } else {
                    for (item in candidates) {
                        val isChecked = item.app.packageName in chosen
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .clip(RoundedCornerShape(10.dp))
                                .clickable { chosen = if (isChecked) chosen - item.app.packageName else chosen + item.app.packageName }
                                .padding(vertical = 4.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                        ) {
                            Checkbox(checked = isChecked, onCheckedChange = {
                                chosen = if (it) chosen + item.app.packageName else chosen - item.app.packageName
                            })
                            Column(Modifier.weight(1f)) {
                                AppText(item.app.name, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                AppText(item.reason, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
                            }
                        }
                    }
                    if (enabling && chosen.isNotEmpty()) {
                        HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .clip(RoundedCornerShape(10.dp))
                                .clickable { syncConfig = !syncConfig }
                                .padding(vertical = 4.dp),
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                        ) {
                            Checkbox(checked = syncConfig, onCheckedChange = { syncConfig = it })
                            AppText("同时将「${target.name}」的隔离配置同步到所选关联组件", style = MaterialTheme.typography.bodySmall)
                        }
                    }
                }
            }
        },
        confirmButton = {
            Button(
                onClick = {
                    val extras = candidates.filter { it.app.packageName in chosen }.map { it.app }
                    if (extras.isEmpty()) {
                        val current = state.policyFor(target)
                        val dirs = if (current.templateIdsCount > 0) current.directWhitelistDirsList else current.whitelistDirsList
                        state.saveApp(target, enabling, dirs, current.templateIdsList)
                    } else {
                        state.batchSetIsolation(
                            targets = listOf(target) + extras,
                            enabled = enabling,
                            copyPolicyFrom = if (enabling && syncConfig) target else null,
                        )
                    }
                    onDismiss()
                },
                enabled = !state.busy,
            ) {
                AppText(
                    when {
                        !enabling && chosen.isEmpty() -> "确认取消隔离"
                        !enabling -> "全部取消隔离 (${chosen.size + 1})"
                        chosen.isEmpty() -> "确认隔离"
                        else -> "一并隔离 (${chosen.size + 1})"
                    },
                )
            }
        },
        dismissButton = {
            Row {
                if (candidates.isNotEmpty()) {
                    TextButton(onClick = {
                        val current = state.policyFor(target)
                        val dirs = if (current.templateIdsCount > 0) current.directWhitelistDirsList else current.whitelistDirsList
                        state.saveApp(target, enabling, dirs, current.templateIdsList)
                        onDismiss()
                    }) { AppText(if (enabling) "仅隔离当前" else "仅取消当前") }
                }
                TextButton(onClick = onDismiss) { AppText("取消") }
            }
        },
    )
}

@Composable
private fun RelatedPolicySyncDialog(
    state: ManagerState,
    source: ManagedApp,
    candidates: List<RelatedIsolationCandidate>,
    onDismiss: () -> Unit,
) {
    var chosen by remember(source.packageName, candidates) {
        mutableStateOf(candidates.map { it.app.packageName }.toSet())
    }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { AppText("同步配置到关联组件？") },
        text = {
            Column(Modifier.heightIn(max = 360.dp).verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                AppText(
                    "检测到以下已开启隔离的关联组件尚未同步「${source.name}」的最新隔离配置（目录、模板与高级规则），是否一并应用相同配置？",
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
                for (item in candidates) {
                    val isChecked = item.app.packageName in chosen
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .clip(RoundedCornerShape(10.dp))
                            .clickable { chosen = if (isChecked) chosen - item.app.packageName else chosen + item.app.packageName }
                            .padding(vertical = 4.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        Checkbox(checked = isChecked, onCheckedChange = {
                            chosen = if (it) chosen + item.app.packageName else chosen - item.app.packageName
                        })
                        Column(Modifier.weight(1f)) {
                            AppText(item.app.name, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium, maxLines = 1, overflow = TextOverflow.Ellipsis)
                            AppText(item.reason, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        }
                    }
                }
            }
        },
        confirmButton = {
            Button(
                onClick = {
                    val extras = candidates.filter { it.app.packageName in chosen }.map { it.app }
                    if (extras.isNotEmpty()) {
                        state.batchSetIsolation(
                            targets = extras,
                            enabled = true,
                            copyPolicyFrom = source,
                        )
                    }
                    onDismiss()
                },
                enabled = chosen.isNotEmpty() && !state.busy,
            ) { AppText("同步相同配置 (${chosen.size})") }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) { AppText("暂不同步") }
        },
    )
}

@Composable
private fun MagiskDenyListStatus(packageName: String) {
    val scope = rememberCoroutineScope()
    var checking by remember(packageName) { mutableStateOf(false) }
    var checked by remember(packageName) { mutableStateOf(false) }
    var result by remember(packageName) { mutableStateOf<MagiskDenyList?>(null) }
    TextButton(
        onClick = {
            checking = true
            scope.launch {
                result = withContext(Dispatchers.IO) { runCatching { DaemonLauncher.magiskDenyList(packageName) }.getOrNull() }
                checked = true
                checking = false
            }
        },
        enabled = !checking,
        contentPadding = PaddingValues(horizontal = 4.dp, vertical = 2.dp),
    ) { AppText(if (checking) "正在检查…" else "检查 Magisk 排除列表") }
    if (checked && !checking) {
        val data = result
        val text = when {
            data == null -> "无法读取 Magisk 排除列表。请检查 Magisk 安装和本应用的 root 授权。"
            data.processes.isEmpty() -> if (data.enforced) "此包名未列入排除列表 · 强制排除已开启" else "此包名未列入排除列表 · 强制排除未开启"
            data.enforced -> "已列入 Magisk 排除列表 · 强制排除已开启。以下进程的自动隔离可能无法生效。"
            else -> "已列入 Magisk 排除列表 · 强制排除未开启。"
        }
        Info(text, data?.let { it.enforced && it.processes.isNotEmpty() } ?: true)
        if (data != null && data.processes.isNotEmpty()) {
            AppText(data.processes.joinToString("、", limit = 8), style = MaterialTheme.typography.bodySmall)
        }
    }
}

@Composable
private fun ExportScreen(state: ManagerState) {
    var editing by remember { mutableStateOf<Int?>(null) }
    var adding by remember { mutableStateOf(false) }
    var deleting by remember { mutableStateOf<Int?>(null) }
    val running = state.connected && state.exporter.metrics.running
    Page {
        item {
            SectionCard {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    IconBadge("export", tint = MaterialTheme.colorScheme.tertiary, containerColor = MaterialTheme.colorScheme.tertiaryContainer, size = 44.dp, iconSize = 22.dp)
                    Column(Modifier.weight(1f)) {
                        Heading("文件导出引擎", "写入完成后自动复制到公共目录")
                    }
                    StatusPill(
                        if (!state.connected) "未连接" else if (running) "运行中" else "已停止",
                        if (running) PillTone.SUCCESS else PillTone.NEUTRAL,
                        leadingDot = true,
                    )
                }
                Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    MetricBlock("已导出", if (state.connected) "${state.exporter.metrics.exportsSucceeded}" else "—", Modifier.weight(1f), highlight = running)
                    MetricBlock("失败", if (state.connected) "${state.exporter.metrics.exportsFailed}" else "—", Modifier.weight(1f))
                    MetricBlock("规则数", "${state.local.exportConfig.rulesCount}", Modifier.weight(1f))
                }
                Button(
                    onClick = { state.toggleExport() },
                    enabled = state.connected && !state.busy && (running || state.local.exportConfig.rulesCount > 0),
                    modifier = Modifier.fillMaxWidth(),
                    shape = RoundedCornerShape(14.dp),
                ) { AppText(if (running) "停止导出" else "启动导出") }
                if (running && state.exporter.activeConfig != ManagerValidation.effectiveExports(state.local.exportConfig)) {
                    Info("运行中的配置与已保存规则不同。停止后重新启动，才会使用下面的规则。", true)
                }
            }
        }
        item {
            Row(Modifier.fillMaxWidth().padding(horizontal = 4.dp), verticalAlignment = Alignment.CenterVertically) {
                Box(Modifier.weight(1f)) { Heading("导出规则", "${state.local.exportConfig.rulesCount} 条 · 运行时不可编辑") }
                Button(
                    onClick = { adding = true },
                    enabled = !running && !state.busy,
                    shape = RoundedCornerShape(999.dp),
                    contentPadding = PaddingValues(horizontal = 14.dp, vertical = 6.dp),
                ) {
                    Glyph("add", null, Modifier.size(16.dp), MaterialTheme.colorScheme.onPrimary)
                    Spacer(Modifier.width(4.dp))
                    AppText("添加规则")
                }
            }
        }
        if (state.local.exportConfig.rulesCount == 0) {
            item { EmptyState("还没有导出规则", "选择应用、来源目录和公共目标目录，然后启动导出。", icon = "export") }
        }
        items(state.local.exportConfig.rulesCount) { index ->
            val rule = state.local.exportConfig.getRules(index)
            val name = state.apps.firstOrNull { it.packageName == rule.packageName }?.name ?: rule.packageName
            SectionCard {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                    Heading(name, rule.packageName)
                    StatusPill(
                        if (rule.backend == ExportBackend.EXPORT_BACKEND_HARD_LINK) "硬链接" else "原子拷贝",
                        PillTone.INFO,
                    )
                }
                PathLabel("来源", rule.sourceDir)
                PathLabel("目标", rule.targetDir)
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                    StatusPill(
                        if (rule.propagateDelete) "同步删除目标" else "保留目标文件",
                        if (rule.propagateDelete) PillTone.WARNING else PillTone.NEUTRAL,
                    )
                    Row {
                        TextButton(onClick = { editing = index }, enabled = !running && !state.busy) { AppText("编辑") }
                        TextButton(onClick = { deleting = index }, enabled = !running && !state.busy) { AppText("删除规则") }
                    }
                }
            }
        }
        if (state.exporter.metrics.lastError.isNotEmpty()) item { Info("上次导出错误：${state.exporter.metrics.lastError}", true) }
        item {
            AppText(
                "导出只在服务运行期间工作。相册扫描由管理界面打开期间的事件连接触发。",
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                modifier = Modifier.padding(horizontal = 4.dp),
            )
        }
    }
    if (adding || editing != null) ExportEditor(state, editing, onDismiss = { adding = false; editing = null })
    if (deleting != null) AlertDialog(
        onDismissRequest = { deleting = null },
        title = { AppText("删除这条规则？") },
        text = { AppText("只删除配置，不删除来源或目标中的文件。") },
        confirmButton = { TextButton(onClick = { state.deleteExport(deleting!!); deleting = null }) { AppText("删除规则") } },
        dismissButton = { TextButton(onClick = { deleting = null }) { AppText("取消") } },
    )
}

@Composable
internal fun PathLabel(label: String, path: String) {
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .clip(RoundedCornerShape(10.dp))
            .background(MaterialTheme.colorScheme.surfaceContainerLow)
            .padding(horizontal = 10.dp, vertical = 7.dp),
        verticalArrangement = Arrangement.spacedBy(2.dp),
    ) {
        AppText(label, style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        SelectionContainer { AppText(path, style = MaterialTheme.typography.bodySmall, fontFamily = FontFamily.Monospace) }
    }
}

@Composable
private fun ExportEditor(state: ManagerState, index: Int?, onDismiss: () -> Unit) {
    val old = index?.let { state.local.exportConfig.getRules(it) }
    var packageName by remember { mutableStateOf(old?.packageName ?: "") }
    val app = state.apps.firstOrNull { it.packageName == packageName }
    var source by remember { mutableStateOf(old?.sourceDir ?: "") }
    var target by remember { mutableStateOf(old?.targetDir ?: "") }
    var delete by remember { mutableStateOf(old?.propagateDelete ?: false) }
    var error by remember { mutableStateOf("") }
    var pickingSource by remember { mutableStateOf(false) }
    var pickingTarget by remember { mutableStateOf(false) }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { AppText(if (old == null) "添加导出规则" else "编辑导出规则") },
        text = {
            Column(Modifier.heightIn(max = 460.dp).verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(12.dp)) {
                AppPicker(state.apps.filter { it.uid % 100000 in 10000..19999 }, app) { selected ->
                    packageName = selected.packageName
                    source = state.isolatedRoot(selected)
                    target = "${state.publicRoot}/Pictures/${selected.packageName}"
                    error = ""
                }
                SectionCard(contentPadding = PaddingValues(12.dp)) {
                    PathLabel("来源目录（应用隔离空间）", source.ifEmpty { "请先选择应用" })
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        OutlinedButton(
                            onClick = { pickingSource = true },
                            enabled = app != null && state.connected && !state.busy,
                            modifier = Modifier.weight(1f),
                        ) { AppText("选择来源子目录") }
                        if (app != null && source != state.isolatedRoot(app)) {
                            TextButton(onClick = { source = state.isolatedRoot(app); error = "" }) {
                                AppText("隔离根目录")
                            }
                        }
                    }
                }
                SectionCard(contentPadding = PaddingValues(12.dp)) {
                    PathLabel("公共目标目录", target.ifEmpty { "请选择导出目标文件夹" })
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        OutlinedButton(
                            onClick = { pickingTarget = true },
                            enabled = app != null && state.connected && !state.busy,
                            modifier = Modifier.weight(1f),
                        ) { AppText("选择公共目录") }
                        if (app != null && !target.endsWith("/${app.packageName}") && target.isNotEmpty()) {
                            TextButton(onClick = { target = "$target/${app.packageName}"; error = "" }) {
                                AppText("放入包名子目录")
                            }
                        }
                    }
                    if (app != null && target != "${state.publicRoot}/Pictures/${app.packageName}") {
                        TextButton(onClick = { target = "${state.publicRoot}/Pictures/${app.packageName}"; error = "" }) {
                            AppText("恢复默认目标")
                        }
                    }
                }
                AppText("来源目录需已存在。未启动过隔离的应用，请先启用规则并重新启动应用。", style = MaterialTheme.typography.bodySmall)
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Checkbox(delete, { delete = it })
                    AppText("同时删除源文件对应的目标副本", style = MaterialTheme.typography.bodyMedium)
                }
                if (delete) Info("开启后，来源文件被删除时会删除相应目标文件。默认关闭更安全。", true)
                if (error.isNotEmpty()) AppText(error, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
            }
        },
        confirmButton = {
            Button(onClick = {
                val chosen = app
                if (chosen == null) { error = "请先选择应用"; return@Button }
                val rule = ExportRule.newBuilder().setPackageName(chosen.packageName).setUserId(chosen.uid / 100000)
                    .setSourceDir(source.trim()).setTargetDir(target.trim()).setBackend(ExportBackend.EXPORT_BACKEND_ATOMIC_COPY).setPropagateDelete(delete).build()
                val check = runCatching {
                    require(ManagerValidation.within(state.isolatedRoot(chosen), rule.sourceDir)) { "来源必须位于所选应用的隔离目录内" }
                    require(ManagerValidation.within(state.publicRoot, rule.targetDir)) { "目标必须位于当前用户的公共存储内" }
                    val config = state.local.exportConfig.toBuilder()
                    if (index == null) config.addRules(rule) else config.setRules(index, rule)
                    ManagerValidation.exports(config.build())
                }
                if (check.isFailure) error = check.exceptionOrNull()?.message ?: "规则无效"
                else { state.saveExport(rule, index); onDismiss() }
            }, enabled = !state.busy) { AppText("保存规则") }
        },
        dismissButton = { TextButton(onClick = onDismiss) { AppText("取消") } },
    )
    if (pickingSource && app != null) {
        DirectoryPicker(state, app = app, title = "选择来源文件夹") { picked ->
            pickingSource = false
            val rel = picked?.firstOrNull().orEmpty()
            if (picked != null) {
                source = if (rel.isEmpty()) state.isolatedRoot(app) else "${state.isolatedRoot(app)}/$rel"
                error = ""
            }
        }
    }
    if (pickingTarget && app != null) {
        DirectoryPicker(state, app = null, userId = state.userId, title = "选择公共目标目录") { picked ->
            pickingTarget = false
            val rel = picked?.firstOrNull().orEmpty()
            if (rel.isNotEmpty()) {
                target = "${state.publicRoot}/$rel"
                error = ""
            }
        }
    }
}

@Composable
internal fun AppPicker(apps: List<ManagedApp>, selected: ManagedApp?, onSelected: (ManagedApp) -> Unit) {
    var open by remember { mutableStateOf(false) }
    var search by remember { mutableStateOf("") }
    OutlinedButton(onClick = { open = true }, modifier = Modifier.fillMaxWidth(), shape = RoundedCornerShape(12.dp)) {
        AppText(selected?.name ?: "选择应用", maxLines = 1, overflow = TextOverflow.Ellipsis)
    }
    if (open) AlertDialog(
        onDismissRequest = { open = false },
        title = { AppText("选择应用") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
                OutlinedTextField(
                    value = search,
                    onValueChange = { search = it },
                    modifier = Modifier.fillMaxWidth(),
                    singleLine = true,
                    label = { AppText("搜索应用") },
                    leadingIcon = { Glyph("search", null) },
                    trailingIcon = {
                        if (search.isNotEmpty()) IconButton(onClick = { search = "" }) { Glyph("close", "清除") }
                    },
                )
                val filteredApps = remember(apps, search) {
                    apps.filter { matchesAppQuery(it, search) }
                        .sortedWith(compareBy<ManagedApp> { it.system }.thenBy { it.name.lowercase() })
                }
                LazyColumn(Modifier.heightIn(max = 320.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    items(filteredApps, key = { it.packageName }) { app ->
                        Surface(
                            onClick = { onSelected(app); open = false },
                            shape = RoundedCornerShape(10.dp),
                            color = MaterialTheme.colorScheme.surfaceContainerLow,
                        ) {
                            Row(
                                modifier = Modifier.fillMaxWidth().padding(10.dp),
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(10.dp),
                            ) {
                                AppIcon(app, 36.dp)
                                Column(Modifier.weight(1f)) {
                                    AppText(app.name, style = MaterialTheme.typography.titleSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                    AppText(app.packageName, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                }
                            }
                        }
                    }
                }
            }
        },
        confirmButton = { TextButton(onClick = { open = false }) { AppText("取消") } },
    )
}

internal fun normalizeMonitorRoots(publicRoot: String, selectedRelativeDirs: Collection<String>): List<String> {
    val candidates = selectedRelativeDirs
        .map { it.trim().trim('/') }
        .filter { it.isNotEmpty() }
        .map { "$publicRoot/$it" }
        .distinct()
        .sorted()
    val kept = mutableListOf<String>()
    for (candidate in candidates) {
        if (kept.none { ManagerValidation.within(it, candidate) }) {
            kept += candidate
        }
    }
    return kept
}

@Composable
internal fun MonitorControls(state: ManagerState) {
    var selectedRoots by rememberSaveable(state.local.monitorConfig) {
        mutableStateOf(
            state.local.monitorConfig.rootsList.filter { it.isNotBlank() && it != state.publicRoot },
        )
    }
    var advanced by rememberSaveable { mutableStateOf(false) }
    var customScope by rememberSaveable(state.local.monitorConfig) {
        mutableStateOf(state.local.monitorConfig.rootsList.let { it.isNotEmpty() && it != listOf(state.publicRoot) })
    }
    var backend by rememberSaveable(state.local.monitorConfig) { mutableStateOf(state.local.monitorConfig.backendValue) }
    var includeSystemProcesses by rememberSaveable(state.local.monitorConfig) { mutableStateOf(state.local.monitorConfig.includeSystemProcesses) }
    var pickingRoots by remember { mutableStateOf(false) }
    var formError by remember { mutableStateOf("") }
    val running = state.connected && state.monitor.metrics.running
    Column(Modifier.verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(12.dp)) {
        Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Column(Modifier.weight(1f)) { Heading("监视状态", "启动后重新打开目标应用以启用调用记录") }
            StatusPill(
                if (!state.connected) "未连接" else if (running) "记录中" else "已停止",
                if (running) PillTone.SUCCESS else PillTone.NEUTRAL,
                leadingDot = true,
            )
        }
        AppText("默认记录当前用户公共存储中的操作，无需填写目录。按应用、路径和结果筛选，请在记录列表使用“筛选”。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        ToggleLine("监视系统与原生进程", includeSystemProcesses) { if (!running && !state.busy) includeSystemProcesses = it }
        AppText(
            "开启后一并记录 root、系统及原生服务对共享存储的操作（含绕过 FUSE 的目录变化，如 oua_classifier）。修改后需重新开始监视生效。",
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        TextButton(onClick = { advanced = !advanced }) { AppText(if (advanced) "收起高级设置" else "高级设置") }
        if (advanced) {
            ToggleLine("自定义采集目录范围", customScope) { if (!running && !state.busy) { customScope = it; formError = "" } }
            if (customScope) {
                OutlinedButton(
                    onClick = { pickingRoots = true },
                    enabled = state.connected && !running && !state.busy,
                    modifier = Modifier.fillMaxWidth(),
                ) {
                    AppText(if (selectedRoots.isEmpty()) "选择监视目录" else "调整监视目录（已选 ${selectedRoots.size} 个）")
                }
                if (selectedRoots.isEmpty()) {
                    AppText("请点击上方按钮勾选需要监视的公共存储文件夹", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                } else {
                    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        for (root in selectedRoots) {
                            val display = root.removePrefix("${state.publicRoot}/").ifEmpty { root }
                            SectionCard(contentPadding = PaddingValues(horizontal = 12.dp, vertical = 6.dp)) {
                                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                                    AppText(display, Modifier.weight(1f), style = MaterialTheme.typography.bodySmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                                    if (!running && !state.busy) {
                                        IconButton(onClick = { selectedRoots = selectedRoots - root; formError = "" }, modifier = Modifier.size(32.dp)) {
                                            Glyph("close", "移除")
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
            Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                for ((value, label) in listOf(0 to "应用调用（推荐）", 1 to "内核目录诊断", 2 to "进程增强")) FilterChip(
                    backend == value,
                    { backend = value },
                    enabled = !running && !state.busy,
                    label = { AppText(label) },
                )
            }
        }
        if (formError.isNotEmpty()) AppText(formError, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
        Button(
            onClick = {
                if (running) state.stopMonitor() else {
                    val config = MonitorConfig.newBuilder()
                        .addAllRoots(if (customScope) selectedRoots else listOf(state.publicRoot))
                        .setBackend(MonitorBackend.forNumber(backend) ?: MonitorBackend.MONITOR_BACKEND_AUTO)
                        .setRetention(state.local.monitorConfig.retention)
                        .setIncludeSystemProcesses(includeSystemProcesses)
                        .build()
                    val check = runCatching {
                        require(config.rootsCount > 0) { "请先选择监视目录" }
                        ManagerValidation.backup(state.local.toBuilder().setMonitorConfig(config).build())
                    }
                    if (check.isFailure) formError = check.exceptionOrNull()?.message ?: "监视目录无效" else state.startMonitor(config)
                }
            },
            enabled = state.connected && !state.busy && (running || monitorUnavailableReason(state.connected, state.rules.moduleInstalled, state.rules.moduleDisabled) == null),
            modifier = Modifier.fillMaxWidth(),
        ) { AppText(if (running) "停止监视" else "开始监视") }
        if (running) AppText(
            if (state.monitor.metrics.backend == MonitorBackend.MONITOR_BACKEND_AUTO && state.monitor.metrics.activeWatches == 0) {
                "当前：应用调用监视（Zygisk）"
            } else {
                "当前：${if (state.monitor.metrics.backend == MonitorBackend.MONITOR_BACKEND_FANOTIFY) "进程增强" else "内核目录诊断"} · ${state.monitor.metrics.activeWatches} 个目录监听"
            },
            style = MaterialTheme.typography.bodySmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
        )
        if (running) AppText("当前采集范围：${state.monitor.activeConfig.rootsList.joinToString("、")}", style = MaterialTheme.typography.bodySmall)
        if (state.monitor.metrics.fallbackReason.isNotEmpty()) Info("内核事件使用兼容模式；启用新版 Zygisk 模块并重启目标应用后，可补充应用调用记录。")
        if (running && state.monitor.activeConfig != ManagerValidation.effectiveMonitor(state.local.monitorConfig)) Info("当前服务使用的目录与本地保存配置不同。停止后重新启动，才能应用本地配置。", true)
    }
    if (pickingRoots) {
        val currentSelection = selectedRoots.mapNotNull { root ->
            root.removePrefix("${state.publicRoot}/").takeIf { it.isNotEmpty() && it != root }
        }
        DirectoryPicker(
            state = state,
            app = null,
            userId = state.userId,
            initialSelection = currentSelection,
            title = "选择监视目录",
        ) { picked ->
            pickingRoots = false
            if (picked != null) {
                selectedRoots = normalizeMonitorRoots(state.publicRoot, picked)
                formError = ""
            }
        }
    }
}

internal fun kindLabel(kind: MonitorKind): String = when (kind) {
    MonitorKind.MONITOR_OPEN -> "打开"
    MonitorKind.MONITOR_ACCESS -> "读取"
    MonitorKind.MONITOR_MODIFY -> "修改"
    MonitorKind.MONITOR_CLOSE_WRITE -> "写入完成"
    MonitorKind.MONITOR_CLOSE_READ -> "读取关闭"
    MonitorKind.MONITOR_CREATE -> "创建"
    MonitorKind.MONITOR_DELETE -> "删除"
    MonitorKind.MONITOR_MOVED_FROM -> "移出 / 重命名来源"
    MonitorKind.MONITOR_MOVED_TO -> "移入 / 重命名目标"
    MonitorKind.MONITOR_ATTRIB -> "属性变化"
    MonitorKind.MONITOR_ROOT_LOST -> "目录监听失效"
    MonitorKind.MONITOR_OVERFLOW -> "事件队列溢出"
    MonitorKind.MONITOR_COVERAGE_GAP -> "监听覆盖空窗"
    else -> "其他操作"
}

@Composable
private fun FilesScreen(
    state: ManagerState,
    app: ManagedApp?,
    shared: Boolean,
    relative: String,
    changeScope: (Boolean) -> Unit,
    open: (String) -> Unit,
    more: () -> Unit,
) {
    val context = LocalContext.current
    val palette = LocalStatusPalette.current
    val segments = if (relative.isEmpty()) emptyList() else relative.split('/')

    Column(Modifier.fillMaxSize()) {
        LazyColumn(
            modifier = Modifier.weight(1f).fillMaxWidth(),
            contentPadding = PaddingValues(horizontal = 16.dp, vertical = 12.dp),
            verticalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            item {
                SectionCard {
                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.SpaceBetween) {
                        Heading(if (shared) "公共存储" else app?.name ?: "应用隔离空间", "点文件查看图片、播放音乐或预览文本")
                        IconButton(onClick = { state.loadFiles(app, shared, relative) }, enabled = state.connected && !state.filesLoading) {
                            Glyph("refresh", "刷新目录")
                        }
                    }
                    if (app != null) {
                        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                            FilterChip(!shared, { changeScope(false) }, label = { AppText("隔离空间") })
                            FilterChip(shared, { changeScope(true) }, label = { AppText("公共空间") })
                        }
                    }
                    Row(
                        modifier = Modifier.horizontalScroll(rememberScrollState()),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(4.dp),
                    ) {
                        FilterChip(selected = relative.isEmpty(), onClick = { open("") }, label = { AppText("根目录") })
                        segments.forEachIndexed { idx, segment ->
                            Glyph("forward", null, Modifier.size(16.dp), MaterialTheme.colorScheme.onSurfaceVariant)
                            val target = segments.take(idx + 1).joinToString("/")
                            FilterChip(
                                selected = idx == segments.lastIndex,
                                onClick = { open(target) },
                                label = { AppText(segment) },
                            )
                        }
                    }
                    FileTools(state, app, shared, relative)
                }
            }
            item { FileTaskPanel(state) }
            if (!state.connected) item { Info("请先连接隔离服务。", true) }
            if (state.fileError.isNotEmpty()) item { Info(state.fileError, true) }
            if (state.filesLoading) item { Box(Modifier.fillMaxWidth().padding(24.dp), contentAlignment = Alignment.Center) { CircularProgressIndicator() } }
            if (!state.filesLoading && state.fileError.isEmpty() && state.files.entriesCount == 0) {
                item { EmptyState("此目录为空", "应用创建文件后，可在这里刷新查看。") }
            }
            items(state.files.entriesList.sortedWith(compareByDescending<yg.storage_isolation.v1.ManagerFileEntry> { it.directory }.thenBy { it.name }), key = { it.name }) { entry ->
                val media = mediaPreviewType(entry.name)
                val (iconName, iconTint, iconBg) = when {
                    entry.symlink -> Triple("link", MaterialTheme.colorScheme.onSurfaceVariant, MaterialTheme.colorScheme.surfaceContainerHigh)
                    entry.directory -> Triple("files", MaterialTheme.colorScheme.primary, MaterialTheme.colorScheme.primaryContainer)
                    media == "image" -> Triple("image", palette.onInfoContainer, palette.infoContainer)
                    media == "audio" -> Triple("audio", palette.onWarningContainer, palette.warningContainer)
                    else -> Triple("document", MaterialTheme.colorScheme.secondary, MaterialTheme.colorScheme.secondaryContainer)
                }
                SectionCard(
                    onClick = {
                        val path = if (relative.isEmpty()) entry.name else "$relative/${entry.name}"
                        if (entry.directory) open(path) else state.previewFile(app, shared, path)
                    },
                    enabled = !entry.symlink && !state.busy,
                    contentPadding = PaddingValues(horizontal = 14.dp, vertical = 10.dp),
                ) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(12.dp),
                    ) {
                        IconBadge(iconName, tint = iconTint, containerColor = iconBg, size = 38.dp, iconSize = 20.dp)
                        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                            AppText(entry.name, style = MaterialTheme.typography.titleSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                            AppText(
                                if (entry.symlink) "符号链接 · 不允许打开"
                                else if (entry.directory) "文件夹"
                                else Formatter.formatShortFileSize(context, entry.size),
                                style = MaterialTheme.typography.bodySmall,
                                color = MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                        if (!entry.symlink) {
                            FileEntryActions(state, state.fileScope(app, shared, if (relative.isEmpty()) entry.name else "$relative/${entry.name}"))
                        }
                        if (entry.directory && !entry.symlink) {
                            Glyph("forward", null, Modifier.size(18.dp), MaterialTheme.colorScheme.onSurfaceVariant)
                        }
                    }
                }
            }
            if (state.files.hasMore) {
                item {
                    OutlinedButton(
                        onClick = more,
                        enabled = !state.filesLoading && state.files.entriesCount <= 16384,
                        modifier = Modifier.fillMaxWidth(),
                    ) { AppText("加载更多") }
                }
            }
        }
        FileClipboardBar(state, app, shared, relative)
    }
}

@Composable
private fun SettingsScreen(
    state: ManagerState,
    backup: () -> Unit,
    restore: () -> Unit,
    report: () -> Unit,
    userBackup: () -> Unit,
    templates: () -> Unit,
) {
    val context = LocalContext.current
    val initial = state.settings.takeUnless { it == ManagerSettings.getDefaultInstance() } ?: state.local.settings
    var subPage by rememberSaveable { mutableStateOf("") }

    Page {
        item {
            SectionCard {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Column(Modifier.weight(1f)) {
                        Heading(
                            "服务与模块",
                            if (!state.connected) "连接状态、root 授权与模块信息"
                            else "服务 ${state.daemonVersion} · ${if (!state.rules.moduleInstalled) "未装模块" else if (state.rules.moduleDisabled) "模块已停用" else "模块 ${state.rules.moduleVersion.trim()}"} · ${state.ping}",
                        )
                    }
                    StatusPill(
                        if (state.connected) "已连接" else "未连接",
                        if (state.connected) PillTone.SUCCESS else PillTone.NEUTRAL,
                        leadingDot = true,
                    )
                }
                if (!state.connected) {
                    Info("请先在 KernelSU 或 Magisk 中授予本应用 root 权限，再返回连接。KernelSU 需同时启用 NyaZygisk 与配套隔离模块。")
                }
                if (state.connected && (!state.rules.moduleInstalled || state.rules.moduleDisabled)) {
                    Info("未启用模块时，root 服务会在应用进程出现后约 1 秒内自动接管隔离。若要消除启动瞬间访问窗口，请安装配套模块并重启。")
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                    if (state.connected) {
                        Button(onClick = { state.connect(true) }, enabled = !state.busy, modifier = Modifier.weight(1f)) { AppText("重启服务") }
                        OutlinedButton(onClick = { state.stopService() }, enabled = !state.busy, modifier = Modifier.weight(1f)) {
                            AppText("停止服务", color = MaterialTheme.colorScheme.error)
                        }
                    } else {
                        Button(onClick = { state.connect(false) }, enabled = !state.busy, modifier = Modifier.weight(1f)) { AppText("启动服务") }
                        OutlinedButton(onClick = { state.connect(true) }, enabled = !state.busy, modifier = Modifier.weight(1f)) { AppText("重启服务") }
                    }
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalAlignment = Alignment.CenterVertically, modifier = Modifier.fillMaxWidth()) {
                    OutlinedButton(onClick = { state.testConnection() }, enabled = state.connected && !state.busy, modifier = Modifier.weight(1f)) { AppText("检测连接") }
                    TextButton(
                        onClick = {
                            val intent = listOf("me.weishu.kernelsu", "com.topjohnwu.magisk")
                                .firstNotNullOfOrNull { context.packageManager.getLaunchIntentForPackage(it) }
                            if (intent == null) state.notice = "未找到 KernelSU 或 Magisk，请手动打开 root 管理器" else context.startActivity(intent)
                        },
                        modifier = Modifier.weight(1f),
                    ) { AppText("打开 root 管理器") }
                }
            }
        }

        item {
            val themeSummary = when (initial.themeMode) { 1 -> "浅色"; 2 -> "深色"; 3 -> "液态玻璃"; else -> "跟随系统" }
            val langSummary = when (initial.languageMode) { 1 -> "简体中文"; 2 -> "English"; else -> "跟随系统" }
            val scaleSummary = "${kotlin.math.round((if (initial.uiScale == 0f) 1f else initial.uiScale) * 100f).toInt()}%"
            SectionCard {
                Heading("个性化与功能配置")
                SettingsNavRow(
                    icon = "tune",
                    title = "外观、语言与缩放",
                    subtitle = "$themeSummary · $langSummary · $scaleSummary",
                    tint = MaterialTheme.colorScheme.primary,
                ) { subPage = "appearance" }
                HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
                SettingsNavRow(
                    icon = "shield",
                    title = "兼容、保留期限与更新",
                    subtitle = if (initial.fuseFixerEnabled) "FuseFixer 已开启" else "FuseFixer 未开启",
                    tint = MaterialTheme.colorScheme.tertiary,
                    badge = if (initial.fuseFixerEnabled) "已开启" else null,
                    badgeTone = PillTone.SUCCESS,
                ) { subPage = "compat" }
                HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
                SettingsNavRow(
                    icon = "boot",
                    title = "开机恢复与新应用自动化",
                    subtitle = listOfNotNull(
                        if (initial.startAtBoot) "开机启动" else null,
                        if (state.local.newAppDefaults.enabled) "新应用自动套用模板" else null,
                    ).joinToString(" · ").ifEmpty { "配置开机恢复与新安装应用模板" },
                    tint = MaterialTheme.colorScheme.secondary,
                    badge = if (state.local.newAppDefaults.enabled) "自动配置" else null,
                    badgeTone = PillTone.INFO,
                ) { subPage = "automation" }
            }
        }

        item {
            SectionCard {
                Heading("配置备份与恢复", "包含隔离规则、导出监视配置与目录模板")
                Button(onClick = backup, enabled = state.connected && !state.busy, modifier = Modifier.fillMaxWidth()) { AppText("导出配置备份") }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                    OutlinedButton(onClick = userBackup, enabled = state.connected && !state.busy, modifier = Modifier.weight(1f)) { AppText("多用户备份") }
                    OutlinedButton(onClick = restore, enabled = state.connected && !state.busy, modifier = Modifier.weight(1f)) { AppText("导入并恢复") }
                }
            }
        }

        item {
            val hasCrash = AppLogger.hasCrashLogs()
            SectionCard {
                Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Column(Modifier.weight(1f)) { Heading("诊断信息", "运行环境、日志查看与问题报告") }
                    if (hasCrash) StatusPill("有崩溃记录", PillTone.DANGER, leadingDot = true)
                }
                DetailLine("管理端", context.packageManager.getPackageInfo(context.packageName, 0).versionName ?: "未知")
                DetailLine("Android", "${android.os.Build.VERSION.RELEASE} / API ${android.os.Build.VERSION.SDK_INT}")
                DetailLine("当前用户", state.userId.toString())
                DetailLine("导出后端", "按规则配置，默认原子拷贝")
                DetailLine(
                    "监视后端",
                    when {
                        !state.connected -> "未检查"
                        state.monitor.metrics.backend == MonitorBackend.MONITOR_BACKEND_AUTO -> "Zygisk 应用调用"
                        state.monitor.metrics.backend == MonitorBackend.MONITOR_BACKEND_FANOTIFY -> "fanotify + inotify"
                        else -> "inotify"
                    },
                )
                if (state.lastError.isNotEmpty()) {
                    HorizontalDivider(color = LocalStatusPalette.current.cardBorder)
                    PathLabel("最近错误", state.lastError)
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
                    Button(onClick = { subPage = "logs" }, modifier = Modifier.weight(1f)) { AppText("查看运行日志") }
                    OutlinedButton(onClick = report, enabled = !state.busy, modifier = Modifier.weight(1f)) { AppText("导出问题报告") }
                }
                AppText("报告包含应用日志、崩溃栈与系统诊断日志，可能出现包名和文件路径，请检查后再分享。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
    }

    when (subPage) {
        "appearance" -> AppearanceSettingsPage(state, initial) { subPage = "" }
        "compat" -> CompatSettingsPage(state, initial) { subPage = "" }
        "automation" -> AutomationSettingsPage(state, initial, templates) { subPage = "" }
        "logs" -> DiagnosticLogsPage(state, report) { subPage = "" }
    }
}

@Composable
private fun DiagnosticLogsPage(state: ManagerState, exportReport: () -> Unit, close: () -> Unit) {
    val context = LocalContext.current
    var category by rememberSaveable { mutableStateOf(0) }
    var search by rememberSaveable { mutableStateOf("") }
    var refreshKey by remember { mutableStateOf(0) }
    var loading by remember { mutableStateOf(true) }
    var bundle by remember { mutableStateOf(DiagnosticLogBundle()) }
    LaunchedEffect(refreshKey, state.connected) {
        loading = true
        bundle = withContext(Dispatchers.IO) { DaemonLauncher.collectLogBundle(includeRootLogs = true) }
        loading = false
    }
    val envAndStorage = listOfNotNull(
        bundle.environmentInfo.takeIf { it.isNotBlank() }?.let { "[device env]\n$it" },
        bundle.storageAndProcesses.takeIf { it.isNotBlank() }?.let { "[storage mounts]\n$it" },
    ).joinToString("\n\n")
    val allCrashLogs = listOfNotNull(
        bundle.crashLogs.takeIf { it.isNotBlank() }?.let { "[app crash]\n$it" },
        bundle.systemCrashLogs.takeIf { it.isNotBlank() },
    ).joinToString("\n\n")
    val rawContent = when (category) {
        1 -> envAndStorage
        2 -> listOfNotNull(
            bundle.appLogs.takeIf { it.isNotBlank() }?.let { "[manager log]\n$it" },
            bundle.appLogcat.takeIf { it.isNotBlank() },
        ).joinToString("\n\n")
        3 -> allCrashLogs
        4 -> bundle.daemonAndBootLogs
        5 -> bundle.exportLogs
        6 -> bundle.zygiskLogs
        else -> listOfNotNull(
            envAndStorage.takeIf { it.isNotBlank() },
            allCrashLogs.takeIf { it.isNotBlank() },
            bundle.appLogs.takeIf { it.isNotBlank() }?.let { "[manager log]\n$it" },
            bundle.daemonAndBootLogs.takeIf { it.isNotBlank() },
            bundle.exportLogs.takeIf { it.isNotBlank() }?.let { "[export log]\n$it" },
            bundle.zygiskLogs.takeIf { it.isNotBlank() }?.let { "[zygisk]\n$it" },
            bundle.appLogcat.takeIf { it.isNotBlank() },
        ).joinToString("\n\n")
    }
    val filteredContent = if (search.isBlank()) rawContent else {
        rawContent.lineSequence().filter { it.contains(search.trim(), ignoreCase = true) }.joinToString("\n")
    }

    EditorPage(
        title = "运行日志与诊断",
        close = close,
        save = { refreshKey++ },
        enabled = !loading,
        confirmLabel = "刷新",
    ) {
        Row(Modifier.horizontalScroll(rememberScrollState()), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            for ((idx, label) in listOf(0 to "全部", 1 to "环境与挂载", 2 to "应用日志", 3 to "崩溃与Tombstone", 4 to "服务与模块", 5 to "导出日志", 6 to "Zygisk")) {
                FilterChip(category == idx, { category = idx }, label = { AppText(label) })
            }
        }
        OutlinedTextField(
            value = search,
            onValueChange = { search = it },
            modifier = Modifier.fillMaxWidth(),
            singleLine = true,
            placeholder = { AppText("按关键词筛选日志") },
            leadingIcon = { Glyph("search", null) },
            trailingIcon = { if (search.isNotEmpty()) IconButton(onClick = { search = "" }) { Glyph("close", "清除") } },
            shape = RoundedCornerShape(24.dp),
        )
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.fillMaxWidth()) {
            OutlinedButton(
                onClick = {
                    val clipboard = context.getSystemService(android.content.ClipboardManager::class.java)
                    clipboard?.setPrimaryClip(android.content.ClipData.newPlainText("storage_isolation_logs", filteredContent))
                    state.notice = "日志已复制"
                },
                enabled = filteredContent.isNotBlank(),
                modifier = Modifier.weight(1f),
            ) { AppText("复制") }
            OutlinedButton(
                onClick = {
                    AppLogger.clearAppLogs()
                    if (category == 3) AppLogger.clearCrashLogs()
                    refreshKey++
                    state.notice = "已清空本地日志"
                },
                modifier = Modifier.weight(1f),
            ) { AppText("清空本地") }
            OutlinedButton(
                onClick = exportReport,
                enabled = !state.busy,
                modifier = Modifier.weight(1f),
            ) { AppText("导出报告") }
        }
        if (bundle.rootError.isNotEmpty() && category in setOf(0, 1, 3, 4, 5, 6)) {
            Info("未取得 root 或读取失败：${bundle.rootError}", true)
        }
        if (loading) {
            Box(Modifier.fillMaxWidth().padding(24.dp), contentAlignment = Alignment.Center) { CircularProgressIndicator() }
        } else if (filteredContent.isBlank()) {
            EmptyState("暂无相关日志", "当前分类下还没有记录。", icon = "bug")
        } else {
            SectionCard {
                SelectionContainer {
                    AppText(
                        filteredContent,
                        modifier = Modifier.fillMaxWidth().horizontalScroll(rememberScrollState()),
                        style = MaterialTheme.typography.bodySmall,
                        fontFamily = FontFamily.Monospace,
                    )
                }
            }
        }
    }
}

@Composable
private fun AppearanceSettingsPage(state: ManagerState, initial: ManagerSettings, close: () -> Unit) {
    var themeMode by remember(initial) { mutableStateOf(initial.themeMode) }
    var dynamicColor by remember(initial) { mutableStateOf(initial.dynamicColor) }
    var accentColor by remember(initial) { mutableStateOf(initial.accentColor) }
    var customColorDialog by remember { mutableStateOf(false) }
    var uiScale by remember(initial) { mutableStateOf(if (initial.uiScale == 0f) 1f else initial.uiScale) }
    var languageMode by remember(initial) { mutableStateOf(initial.languageMode) }
    val isPreset = LIQUID_GLASS_ACCENT_PRESETS.any { it.argb == accentColor }
    EditorPage(
        title = "外观、语言与缩放",
        close = close,
        save = {
            state.savePresentationSettings(
                initial.toBuilder()
                    .setThemeMode(themeMode)
                    .setDynamicColor(dynamicColor)
                    .setAccentColor(accentColor)
                    .setUiScale(uiScale)
                    .setLanguageMode(languageMode)
                    .build(),
            )
            close()
        },
        enabled = !state.busy,
    ) {
        SectionCard {
            Heading("外观主题")
            @OptIn(ExperimentalLayoutApi::class)
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                for ((value, label) in listOf(0 to "跟随系统", 1 to "浅色", 2 to "深色", 3 to "液态玻璃")) {
                    FilterChip(themeMode == value, { themeMode = value }, label = { AppText(label) })
                }
            }
            ToggleLine("动态取色", dynamicColor) { dynamicColor = it }
            if (themeMode == 3) {
                HorizontalDivider(color = MaterialTheme.colorScheme.outlineVariant.copy(alpha = 0.5f))
                Heading("液态玻璃强调色")
                Row(
                    Modifier.horizontalScroll(rememberScrollState()),
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    for (preset in LIQUID_GLASS_ACCENT_PRESETS) {
                        val selected = accentColor == preset.argb
                        val swatchColor = if (preset.argb == 0) Color(0xFF0A6E5C) else Color(preset.argb)
                        Column(
                            horizontalAlignment = Alignment.CenterHorizontally,
                            verticalArrangement = Arrangement.spacedBy(4.dp),
                            modifier = Modifier
                                .clip(RoundedCornerShape(10.dp))
                                .clickable { accentColor = preset.argb }
                                .padding(horizontal = 4.dp, vertical = 2.dp),
                        ) {
                            Box(
                                contentAlignment = Alignment.Center,
                                modifier = Modifier
                                    .size(34.dp)
                                    .clip(CircleShape)
                                    .background(swatchColor)
                                    .border(
                                        width = if (selected) 2.5.dp else 1.dp,
                                        color = if (selected) MaterialTheme.colorScheme.onSurface else Color.White.copy(alpha = 0.65f),
                                        shape = CircleShape,
                                    ),
                            ) {
                                if (selected) {
                                    Glyph("check", null, Modifier.size(18.dp), Color.White)
                                }
                            }
                            AppText(
                                preset.label,
                                style = MaterialTheme.typography.labelSmall,
                                color = if (selected) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
                            )
                        }
                    }
                    val customSelected = accentColor != 0 && !isPreset
                    Column(
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.spacedBy(4.dp),
                        modifier = Modifier
                            .clip(RoundedCornerShape(10.dp))
                            .clickable { customColorDialog = true }
                            .padding(horizontal = 4.dp, vertical = 2.dp),
                    ) {
                        Box(
                            contentAlignment = Alignment.Center,
                            modifier = Modifier
                                .size(34.dp)
                                .clip(CircleShape)
                                .background(
                                    if (customSelected) Brush.linearGradient(listOf(Color(accentColor), Color(accentColor)))
                                    else Brush.sweepGradient(
                                        listOf(
                                            Color(0xFFEF4444),
                                            Color(0xFFF59E0B),
                                            Color(0xFF10B981),
                                            Color(0xFF3B82F6),
                                            Color(0xFF8B5CF6),
                                            Color(0xFFEF4444),
                                        ),
                                    ),
                                )
                                .border(
                                    width = if (customSelected) 2.5.dp else 1.dp,
                                    color = if (customSelected) MaterialTheme.colorScheme.onSurface else Color.White.copy(alpha = 0.65f),
                                    shape = CircleShape,
                                ),
                        ) {
                            Glyph(if (customSelected) "check" else "edit", null, Modifier.size(16.dp), Color.White)
                        }
                        AppText(
                            if (customSelected) formatHexColor(accentColor) else "自定义",
                            style = MaterialTheme.typography.labelSmall,
                            color = if (customSelected) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurfaceVariant,
                        )
                    }
                }
                AppText(
                    if (accentColor == 0) {
                        if (dynamicColor) "当前使用默认强调色（已开启系统动态取色）。" else "当前使用液态玻璃默认青翠强调色。"
                    } else {
                        "已选强调色 ${formatHexColor(accentColor)}，保存后将同步应用于液态玻璃光晕与控件。"
                    },
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant,
                )
            }
        }
        SectionCard {
            Heading("界面语言")
            @OptIn(ExperimentalLayoutApi::class)
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                for ((value, label) in listOf(0 to "跟随系统", 1 to "简体中文", 2 to "English")) {
                    FilterChip(languageMode == value, { languageMode = value }, label = { AppText(label) })
                }
            }
        }
        SectionCard {
            Heading("页面缩放")
            @OptIn(ExperimentalLayoutApi::class)
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                for (value in listOf(0.85f, 1f, 1.15f, 1.3f)) {
                    FilterChip(uiScale == value, { uiScale = value }, label = { AppText("${kotlin.math.round(value * 100f).toInt()}%") })
                }
            }
        }
    }
    if (customColorDialog) {
        CustomAccentColorDialog(
            initialArgb = if (accentColor != 0) accentColor else 0xFF2563EB.toInt(),
            onDismiss = { customColorDialog = false },
            onConfirm = { picked ->
                accentColor = picked
                customColorDialog = false
            },
        )
    }
}

@Composable
private fun CustomAccentColorDialog(
    initialArgb: Int,
    onDismiss: () -> Unit,
    onConfirm: (Int) -> Unit,
) {
    val initialHsl = remember(initialArgb) { argbToHsl(initialArgb) }
    var hue by remember(initialArgb) { mutableStateOf(initialHsl[0]) }
    var saturation by remember(initialArgb) { mutableStateOf(initialHsl[1].coerceIn(0.15f, 1f)) }
    var lightness by remember(initialArgb) { mutableStateOf(initialHsl[2].coerceIn(0.22f, 0.78f)) }
    var hexText by remember(initialArgb) { mutableStateOf(formatHexColor(initialArgb)) }
    val currentArgb = hslToArgb(hue, saturation, lightness)
    val hexError = parseHexColor(hexText) == null

    AlertDialog(
        onDismissRequest = onDismiss,
        title = { AppText("自定义液态玻璃强调色") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
                Row(
                    Modifier
                        .fillMaxWidth()
                        .height(48.dp)
                        .clip(RoundedCornerShape(14.dp))
                        .background(Color(currentArgb))
                        .padding(horizontal = 14.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.SpaceBetween,
                ) {
                    AppText("预览效果", color = Color.White, fontWeight = FontWeight.SemiBold)
                    AppText(formatHexColor(currentArgb), color = Color.White, fontFamily = FontFamily.Monospace)
                }
                OutlinedTextField(
                    value = hexText,
                    onValueChange = { raw ->
                        hexText = raw.take(7)
                        parseHexColor(raw)?.let { parsed ->
                            val nextHsl = argbToHsl(parsed)
                            hue = nextHsl[0]
                            saturation = nextHsl[1].coerceIn(0.15f, 1f)
                            lightness = nextHsl[2].coerceIn(0.22f, 0.78f)
                        }
                    },
                    label = { AppText("HEX 颜色值（如 #2563EB）") },
                    singleLine = true,
                    isError = hexError,
                    modifier = Modifier.fillMaxWidth(),
                )
                Column {
                    AppText("色相 ${kotlin.math.round(hue).toInt()}°", style = MaterialTheme.typography.labelMedium)
                    Slider(
                        value = hue,
                        onValueChange = {
                            hue = it
                            hexText = formatHexColor(hslToArgb(hue, saturation, lightness))
                        },
                        valueRange = 0f..360f,
                    )
                }
                Column {
                    AppText("饱和度 ${kotlin.math.round(saturation * 100f).toInt()}%", style = MaterialTheme.typography.labelMedium)
                    Slider(
                        value = saturation,
                        onValueChange = {
                            saturation = it
                            hexText = formatHexColor(hslToArgb(hue, saturation, lightness))
                        },
                        valueRange = 0.15f..1f,
                    )
                }
                Column {
                    AppText("亮度 ${kotlin.math.round(lightness * 100f).toInt()}%", style = MaterialTheme.typography.labelMedium)
                    Slider(
                        value = lightness,
                        onValueChange = {
                            lightness = it
                            hexText = formatHexColor(hslToArgb(hue, saturation, lightness))
                        },
                        valueRange = 0.22f..0.78f,
                    )
                }
            }
        },
        confirmButton = {
            Button(
                onClick = { onConfirm(parseHexColor(hexText) ?: currentArgb) },
                enabled = !hexError,
            ) { AppText("使用此颜色") }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) { AppText("取消") }
        },
    )
}

@Composable
private fun CompatSettingsPage(state: ManagerState, initial: ManagerSettings, close: () -> Unit) {
    var fuseFixer by remember(initial) { mutableStateOf(initial.fuseFixerEnabled) }
    var retention by remember(initial) { mutableStateOf(initial.monitorConfig.retention) }
    var updateOnLaunch by remember(initial) { mutableStateOf(initial.updateCheckOnLaunch) }
    var updateChannel by remember(initial) { mutableStateOf(initial.updateChannel) }
    var updateRepository by remember(initial) {
        mutableStateOf(UpdateChecker.effectiveRepository(initial.updateRepository))
    }
    EditorPage(
        title = "兼容、保留期限与更新",
        close = close,
        save = {
            val monitor = initial.monitorConfig.toBuilder().setRetention(retention).build()
            val normalizedRepository = UpdateChecker.effectiveRepository(updateRepository).let { repo ->
                runCatching { UpdateChecker.normalizeRepository(repo) }.getOrDefault(repo)
            }
            state.savePresentationSettings(
                initial.toBuilder()
                    .setFuseFixerEnabled(fuseFixer)
                    .setUpdateCheckOnLaunch(updateOnLaunch)
                    .setUpdateChannel(updateChannel)
                    .setUpdateRepository(normalizedRepository)
                    .setMonitorConfig(monitor)
                    .build(),
            )
            close()
        },
        enabled = !state.busy,
    ) {
        SectionCard {
            Heading("MediaProvider 兼容")
            ToggleLine("启用 FuseFixer", fuseFixer) { fuseFixer = it }
            AppText("修复 MediaProvider FUSE、私有 SQLite 所有权和 passthrough 路径兼容。启用后需重启 MediaProvider 或设备。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        SectionCard {
            Heading("监视记录保留期限")
            @OptIn(ExperimentalLayoutApi::class)
            FlowRow(
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalArrangement = Arrangement.spacedBy(4.dp),
            ) {
                for ((value, label) in listOf(
                    MonitorRetention.MONITOR_RETENTION_DEFAULT to "7 天",
                    MonitorRetention.MONITOR_RETENTION_ONE_HOUR to "1 小时",
                    MonitorRetention.MONITOR_RETENTION_SIX_HOURS to "6 小时",
                    MonitorRetention.MONITOR_RETENTION_ONE_DAY to "1 天",
                    MonitorRetention.MONITOR_RETENTION_THREE_DAYS to "3 天",
                    MonitorRetention.MONITOR_RETENTION_ONE_WEEK to "1 周",
                    MonitorRetention.MONITOR_RETENTION_ONE_MONTH to "1 月",
                    MonitorRetention.MONITOR_RETENTION_FOREVER to "永久",
                )) {
                    FilterChip(retention == value, { retention = value }, label = { AppText(label) })
                }
            }
        }
        SectionCard {
            Heading("更新检查")
            ToggleLine("启动时检查更新", updateOnLaunch) { updateOnLaunch = it }
            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                FilterChip(updateChannel == 0, { updateChannel = 0 }, label = { AppText("稳定版") })
                FilterChip(updateChannel == 1, { updateChannel = 1 }, label = { AppText("预发布") })
            }
            OutlinedTextField(
                updateRepository,
                { updateRepository = it },
                Modifier.fillMaxWidth(),
                label = { AppText("GitHub 更新仓库") },
                singleLine = true,
                placeholder = { AppText(UpdateChecker.DEFAULT_REPOSITORY) },
            )
            OutlinedButton(
                onClick = {
                    state.checkForUpdates(
                        UpdateChecker.effectiveRepository(updateRepository),
                        updateChannel == 1,
                    )
                },
                enabled = !state.busy,
                modifier = Modifier.fillMaxWidth(),
            ) { AppText("立即检查更新") }
            if (state.updateError.isNotEmpty()) AppText(state.updateError, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
        }
    }
}

@Composable
private fun AutomationSettingsPage(state: ManagerState, initial: ManagerSettings, templates: () -> Unit, close: () -> Unit) {
    var boot by remember(initial) { mutableStateOf(initial.startAtBoot) }
    var exports by remember(initial) { mutableStateOf(initial.restoreExport) }
    var monitoring by remember(initial) { mutableStateOf(initial.restoreMonitor) }
    var early by remember(initial) { mutableStateOf(initial.earlyStart) }
    EditorPage(
        title = "开机恢复与自动化",
        close = close,
        save = {
            if (state.connected) {
                state.saveSettings(
                    initial.toBuilder()
                        .setStartAtBoot(boot)
                        .setRestoreExport(exports)
                        .setRestoreMonitor(monitoring)
                        .setEarlyStart(early)
                        .build(),
                )
            }
            close()
        },
        enabled = state.connected && !state.busy,
        confirmLabel = "保存启动设置",
    ) {
        SectionCard {
            Heading("开机恢复", "开机启动服务、导出与监视")
            ToggleLine("开机启动隔离服务", boot) { boot = it }
            ToggleLine("恢复文件导出", exports) { exports = it }
            ToggleLine("恢复文件监视", monitoring) { monitoring = it }
            ToggleLine("提前启动服务进程", early) { early = it }
            if (boot) AppText("开机后由模块或管理器启动服务，已有服务时不重复启动。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            if (!state.connected) Info("请先连接隔离服务再保存开机启动设置。", true)
        }
        NewAppDefaultsSettings(state) { close(); templates() }
    }
}

@Composable
private fun NewAppDefaultsSettings(state: ManagerState, templates: () -> Unit) {
    val initial = state.local.newAppDefaults
    var enabled by remember(initial) { mutableStateOf(initial.enabled) }
    var ids by remember(initial) { mutableStateOf(initial.templateIdsList.toSet()) }
    SectionCard {
        Heading("新应用自动配置")
        ToggleLine("为新应用自动开启隔离", enabled) { enabled = it }
        if (enabled) {
            AppText("预选目录模板", style = MaterialTheme.typography.labelLarge)
            for (template in state.local.folderTemplatesList) {
                Row(
                    Modifier.fillMaxWidth().clickable { ids = if (template.id in ids) ids - template.id else ids + template.id },
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    Checkbox(template.id in ids, null)
                    AppText(template.title)
                }
            }
            TextButton(onClick = templates) { AppText(if (state.local.folderTemplatesCount == 0) "创建目录模板" else "管理目录模板") }
            AppText("仅处理开启后新安装的应用，不覆盖已有规则。后台检查可能延迟，重新打开目标应用后生效。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
        if (enabled != initial.enabled || ids != initial.templateIdsList.toSet()) {
            Button(
                onClick = { state.setNewAppDefaults(enabled, ids) },
                enabled = !state.busy && (!enabled || state.connected && ids.isNotEmpty()),
                modifier = Modifier.fillMaxWidth(),
            ) { AppText("保存自动配置") }
        }
        if (state.newAppStatus.isNotEmpty()) AppText(state.newAppStatus, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
    }
}

@Composable
private fun DetailLine(label: String, value: String) {
    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(16.dp), verticalAlignment = Alignment.CenterVertically) {
        AppText(label, Modifier.weight(1f), style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
        AppText(value, Modifier.weight(1.3f), textAlign = TextAlign.End, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium)
    }
}
