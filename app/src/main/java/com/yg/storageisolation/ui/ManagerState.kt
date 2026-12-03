package com.yg.storageisolation.ui

import android.content.ContentValues
import android.content.Context
import android.content.Intent
import android.content.pm.ApplicationInfo
import android.net.Uri
import android.os.Environment
import android.os.Process
import android.provider.MediaStore
import android.provider.Settings
import android.text.format.Formatter
import android.util.AtomicFile
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.core.content.FileProvider
import androidx.core.graphics.drawable.toBitmap
import com.yg.storageisolation.daemon.DaemonLauncher
import com.yg.storageisolation.ipc.DaemonClient
import java.io.File
import java.io.IOException
import java.util.Locale
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.async
import kotlinx.coroutines.awaitAll
import kotlinx.coroutines.coroutineScope
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import yg.storage_isolation.v1.ExportControlReply
import yg.storage_isolation.v1.ExportRule
import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.ManagerFileRequest
import yg.storage_isolation.v1.ManagerFiles
import yg.storage_isolation.v1.ManagerRule
import yg.storage_isolation.v1.ManagerRules
import yg.storage_isolation.v1.ManagerRuntime
import yg.storage_isolation.v1.ManagerSaveRules
import yg.storage_isolation.v1.MonitorConfig
import yg.storage_isolation.v1.MonitorControlReply
import yg.storage_isolation.v1.MonitorRecord
import yg.storage_isolation.v1.MonitorReadReply
import yg.storage_isolation.v1.MonitorReadRequest
import yg.storage_isolation.v1.MsgType
import yg.storage_isolation.v1.Ping
import yg.storage_isolation.v1.Pong
import yg.storage_isolation.v1.ProviderPolicy
import yg.storage_isolation.v1.ServiceStatus
import yg.storage_isolation.v1.ManagerFileMutation
import yg.storage_isolation.v1.ManagerFilePlan
import yg.storage_isolation.v1.ManagerFileTasks
import yg.storage_isolation.v1.ManagerSpace
import yg.storage_isolation.v1.StorageLocation
import yg.storage_isolation.v1.ManagerSettings
import yg.storage_isolation.v1.NewAppDefaults

data class ManagedApp(val name: String, val packageName: String, val uid: Int, val system: Boolean, val icon: ImageBitmap?,
                      val requestsStorage: Boolean = false, val sharedUserId: String = "")

internal fun defaultProviderPolicy(): ProviderPolicy = ProviderPolicy.newBuilder()
    .setRestrictMedia(true)
    .setRestrictDownloads(true)
    .build()

internal fun mergeAppIcons(apps: List<ManagedApp>, icons: Map<String, ImageBitmap?>): List<ManagedApp> =
    apps.map { app -> icons[app.packageName]?.let { app.copy(icon = it) } ?: app }

internal fun sharedUidMembers(apps: List<ManagedApp>, app: ManagedApp): List<ManagedApp> {
    val members = apps.filter { it.uid == app.uid }.sortedBy { it.packageName }
    return if (members.size > 1) members else listOf(app)
}

internal data class RelatedIsolationCandidate(
    val app: ManagedApp,
    val reason: String,
    val defaultChecked: Boolean,
)

internal fun findRelatedAppsForIsolation(
    target: ManagedApp,
    allApps: List<ManagedApp>,
    rules: List<ManagerRule>,
): List<RelatedIsolationCandidate> {
    val targetUser = target.uid / 100000
    val seen = linkedMapOf<String, RelatedIsolationCandidate>()
    val candidates = allApps.filter {
        it.packageName != target.packageName &&
            it.uid / 100000 == targetUser &&
            it.uid % 100000 in 10000..19999
    }
    for (other in candidates) {
        if (other.uid == target.uid) {
            seen[other.packageName] = RelatedIsolationCandidate(other, "共享同一 UID（将自动同步生效）", true)
        }
    }
    for (rule in rules) {
        if (rule.policy.userId != targetUser) continue
        val readsTarget = rule.policy.sharedFoldersList.any { it.ownerPackage == target.packageName }
        if (readsTarget) {
            val matched = candidates.firstOrNull { it.packageName == rule.policy.packageName }
            if (matched != null && matched.packageName !in seen) {
                seen[matched.packageName] = RelatedIsolationCandidate(matched, "读取此应用的共享目录", true)
            }
        }
    }
    if (target.system) {
        val parts = target.packageName.split('.')
        val genericSecond = setOf("android", "google", "qualcomm", "qti")
        val familyPrefix = when {
            parts.size >= 3 && parts[1] in genericSecond -> parts.take(3).joinToString(".") + "."
            parts.size >= 2 -> parts.take(2).joinToString(".") + "."
            else -> ""
        }
        if (familyPrefix.isNotEmpty()) {
            for (other in candidates) {
                if (other.packageName in seen || !other.system || !other.requestsStorage) continue
                if (other.packageName.startsWith(familyPrefix)) {
                    seen[other.packageName] = RelatedIsolationCandidate(other, "同组系统存储组件（可能读写共同目录）", true)
                }
            }
        }
    }
    return seen.values.take(12)
}

internal val storagePermissions = setOf(
    "android.permission.READ_EXTERNAL_STORAGE", "android.permission.WRITE_EXTERNAL_STORAGE",
    "android.permission.MANAGE_EXTERNAL_STORAGE", "android.permission.READ_MEDIA_IMAGES",
    "android.permission.READ_MEDIA_VIDEO", "android.permission.READ_MEDIA_AUDIO",
    "android.permission.READ_MEDIA_VISUAL_USER_SELECTED",
)

class ManagerState(val context: Context, val client: DaemonClient, private val scope: CoroutineScope) {
    init { AppLogger.init(context) }
    var monitorDetailPackage by mutableStateOf<String?>(null)
    var monitorFilterJump by mutableStateOf<String?>(null)
    internal var pendingPolicySync by mutableStateOf<Pair<ManagedApp, List<RelatedIsolationCandidate>>?>(null)
    fun monitorAppDetails(app: ManagedApp) { monitorDetailPackage = app.packageName }
    fun openMonitorForApp(app: ManagedApp) {
        val nextFilter = local.monitorFilter.toBuilder()
            .setPackageMode(1)
            .clearPackages()
            .addPackages(app.packageName)
            .clearBeforeSequence()
            .clearAfterSequence()
            .build()
        monitorFilter(nextFilter)
        monitorFilterJump = app.packageName
    }
    val userId = Process.myUid() / 100000
    val publicRoot = "/storage/emulated/$userId"
    var appListUserId by mutableStateOf(userId)
        private set
    var appListUsers by mutableStateOf(listOf(userId))
    var appIcons by mutableStateOf<Map<String, ImageBitmap>>(emptyMap())
        private set
    private var iconLoadJob: Job? = null
    private var labelLoadJob: Job? = null
    private var updateDownloadJob: Job? = null
        private set
    var otherUserApps by mutableStateOf<List<ManagedApp>>(emptyList())
        private set
    val displayedApps get() = if (appListUserId == userId) apps else otherUserApps

    fun chooseAppUser(id: Int) = task { loadAppUser(id) }

    private suspend fun loadAppUser(id: Int) {
        val users = withContext(Dispatchers.IO) { DaemonLauncher.androidUserIds() }
        appListUsers = users
        require(id in users) { "Android 用户已不存在" }
        val loaded = if (id == userId) emptyList() else withContext(Dispatchers.IO) {
            val installed = DaemonLauncher.installedAppUids(setOf(id))[id] ?: error("无法读取所选用户的应用")
            val system = DaemonLauncher.installedAppUids(setOf(id), systemOnly = true)[id] ?: error("无法读取系统应用标记")
            installed.map { (name, uid) ->
                apps.firstOrNull { it.packageName == name }?.copy(uid = uid)
                    ?: ManagedApp(name, name, uid, name in system, null)
            }.sortedWith(compareBy<ManagedApp> { it.name.lowercase() }.thenBy { it.packageName })
        }
        otherUserApps = loaded
        appListUserId = id
        context.getSharedPreferences("app-list", Context.MODE_PRIVATE).edit().putInt("user", id).apply()
    }

    fun refreshAppUsers() = task {
        appListUsers = withContext(Dispatchers.IO) { DaemonLauncher.androidUserIds() }
    }
    private val store = AtomicFile(File(context.filesDir, "manager-settings.pb"))
    private val appLoadLock = Mutex()
    private var appsLoaded = false
    private var newAppGeneration = 0L
    private var runtimePollAt = 0L
    var newAppStatus by mutableStateOf("")
        private set
    var apps by mutableStateOf<List<ManagedApp>>(emptyList())
        private set
    var appsLoading by mutableStateOf(false)
        private set
    var busy by mutableStateOf(false)
        private set
    var connected by mutableStateOf(false)
        private set
    var notice by mutableStateOf("")
    var lastError by mutableStateOf("")
        private set
    var daemonVersion by mutableStateOf("—")
        private set
    var ping by mutableStateOf("尚未检测")
        private set
    var rules by mutableStateOf(ManagerRules.getDefaultInstance())
        private set
    var runtime by mutableStateOf(ManagerRuntime.getDefaultInstance())
        private set
    var exporter by mutableStateOf(ExportControlReply.getDefaultInstance())
        private set
    var monitor by mutableStateOf(MonitorControlReply.getDefaultInstance())
        private set
    var logs by mutableStateOf<List<MonitorRecord>>(emptyList())
        private set
    var logGap by mutableStateOf(false)
        private set
    var historyMore by mutableStateOf(false)
        private set
    var historyLive by mutableStateOf(true)
        private set
    var local by mutableStateOf(ManagerBackup.newBuilder().setFormatVersion(1).build())
        private set
    var files by mutableStateOf(ManagerFiles.getDefaultInstance())
        private set
    var fileError by mutableStateOf("")
        private set
    var filesLoading by mutableStateOf(false)
        private set
    private var fileJob: Job? = null
    private var fileGeneration = 0
    var preview by mutableStateOf<String?>(null)
    var mediaPreview by mutableStateOf<ManagerFileRequest?>(null)
    var fileClipboard by mutableStateOf<ManagerFileMutation?>(null)
    var filePlan by mutableStateOf<ManagerFilePlan?>(null)
    internal var fileMutation: ManagerFileMutation? = null
    var fileTasks by mutableStateOf(ManagerFileTasks.getDefaultInstance())
        internal set
    var fileSpace by mutableStateOf<ManagerSpace?>(null)
    var fileStorageLocation by mutableStateOf<StorageLocation?>(null)
    var fileRefresh by mutableStateOf(0)
        internal set
    var settings by mutableStateOf(ManagerSettings.getDefaultInstance())
        private set
    var importPreview by mutableStateOf<ManagerBackup?>(null)
        private set
    internal var userRulePreview by mutableStateOf<ManagerBackup?>(null)
        private set
    var importSkipped by mutableStateOf(0)
        private set
    var updateInfo by mutableStateOf<UpdateInfo?>(null)
        private set
    var updateError by mutableStateOf("")
        private set
    var updateDownloading by mutableStateOf(false)
        private set
    var updateDownloadProgress by mutableStateOf<Float?>(null)
        private set
    var updateDownloadText by mutableStateOf("")
        private set
    var updateDownloadError by mutableStateOf("")
        private set
    var updateDownloadedApk by mutableStateOf<File?>(null)
        private set

    fun dismissUpdate() {
        updateDownloadJob?.cancel()
        updateDownloadJob = null
        updateDownloading = false
        updateDownloadProgress = null
        updateDownloadText = ""
        updateDownloadError = ""
        updateDownloadedApk = null
        updateInfo = null
    }

    fun cancelUpdateDownload() {
        updateDownloadJob?.cancel()
        updateDownloadJob = null
        updateDownloading = false
        updateDownloadProgress = null
        updateDownloadText = ""
    }

    fun downloadAndInstallUpdate(info: UpdateInfo) {
        val asset = info.apkAsset ?: run {
            updateDownloadError = "该版本未附带可直接下载的 APK 安装包，请打开发布页手动下载。"
            return
        }
        if (updateDownloading) return
        updateDownloadJob?.cancel()
        updateDownloadJob = scope.launch {
            updateDownloading = true
            updateDownloadError = ""
            updateDownloadProgress = 0f
            updateDownloadText = "正在连接下载服务器…"
            try {
                val target = File(File(context.cacheDir, "updates"), asset.name)
                val file = withContext(Dispatchers.IO) {
                    UpdateChecker.downloadAsset(
                        downloadUrl = asset.downloadUrl,
                        destination = target,
                        expectedSize = asset.sizeBytes,
                    ) { downloaded, total ->
                        val fraction = if (total > 0) (downloaded.toFloat() / total.toFloat()).coerceIn(0f, 1f) else null
                        val label = if (total > 0) {
                            "正在下载安装包 · ${Formatter.formatShortFileSize(context, downloaded)} / ${Formatter.formatShortFileSize(context, total)}"
                        } else {
                            "正在下载安装包 · ${Formatter.formatShortFileSize(context, downloaded)}"
                        }
                        scope.launch {
                            updateDownloadProgress = fraction
                            updateDownloadText = label
                        }
                    }
                }
                updateDownloadedApk = file
                updateDownloadProgress = 1f
                updateDownloadText = "安装包已就绪，正在拉起系统安装器…"
                installDownloadedApk(file)
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (error: Exception) {
                updateDownloadError = error.message ?: "下载安装包失败"
                updateDownloadText = ""
                updateDownloadProgress = null
            } finally {
                updateDownloading = false
            }
        }
    }

    fun installDownloadedApk(file: File) {
        if (!file.isFile) {
            updateDownloadError = "安装包文件不存在，请重新下载"
            updateDownloadedApk = null
            return
        }
        if (!context.packageManager.canRequestPackageInstalls()) {
            notice = "请先允许「存储空间隔离」安装未知应用，授权后返回点击立即安装"
            val intent = Intent(
                Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                Uri.parse("package:${context.packageName}"),
            ).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
            runCatching { context.startActivity(intent) }
                .onFailure { updateDownloadError = "无法打开安装权限设置页：${it.message}" }
            return
        }
        val uri = FileProvider.getUriForFile(context, "${context.packageName}.fileprovider", file)
        val intent = Intent(Intent.ACTION_VIEW).apply {
            setDataAndType(uri, "application/vnd.android.package-archive")
            addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_GRANT_READ_URI_PERMISSION)
        }
        runCatching { context.startActivity(intent) }
            .onFailure { updateDownloadError = "无法拉起系统安装器：${it.message}" }
    }

    fun downloadZygiskModule(info: UpdateInfo) {
        val asset = info.zygiskAsset ?: return
        if (updateDownloading) return
        updateDownloadJob?.cancel()
        updateDownloadJob = scope.launch {
            updateDownloading = true
            updateDownloadError = ""
            updateDownloadProgress = 0f
            updateDownloadText = "正在下载 Zygisk 模块…"
            try {
                val cached = File(File(context.cacheDir, "updates"), asset.name)
                val file = withContext(Dispatchers.IO) {
                    UpdateChecker.downloadAsset(
                        downloadUrl = asset.downloadUrl,
                        destination = cached,
                        expectedSize = asset.sizeBytes,
                    ) { downloaded, total ->
                        val fraction = if (total > 0) (downloaded.toFloat() / total.toFloat()).coerceIn(0f, 1f) else null
                        val label = if (total > 0) {
                            "正在下载 Zygisk 模块 · ${Formatter.formatShortFileSize(context, downloaded)} / ${Formatter.formatShortFileSize(context, total)}"
                        } else {
                            "正在下载 Zygisk 模块 · ${Formatter.formatShortFileSize(context, downloaded)}"
                        }
                        scope.launch {
                            updateDownloadProgress = fraction
                            updateDownloadText = label
                        }
                    }
                }
                withContext(Dispatchers.IO) {
                    val values = ContentValues().apply {
                        put(MediaStore.Downloads.DISPLAY_NAME, asset.name)
                        put(MediaStore.Downloads.MIME_TYPE, "application/zip")
                        put(MediaStore.Downloads.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS)
                        put(MediaStore.Downloads.IS_PENDING, 1)
                    }
                    val resolver = context.contentResolver
                    val targetUri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values)
                        ?: throw IOException("无法写入系统下载目录")
                    try {
                        resolver.openOutputStream(targetUri)?.use { out ->
                            file.inputStream().use { input -> input.copyTo(out) }
                        } ?: throw IOException("无法打开下载输出流")
                        values.clear()
                        values.put(MediaStore.Downloads.IS_PENDING, 0)
                        resolver.update(targetUri, values, null, null)
                    } catch (error: Throwable) {
                        resolver.delete(targetUri, null, null)
                        throw error
                    }
                }
                updateDownloadProgress = 1f
                updateDownloadText = "已保存到「下载/${asset.name}」，可在 KernelSU / Magisk 中刷入"
                notice = "Zygisk 模块已保存到下载目录：${asset.name}"
            } catch (cancelled: CancellationException) {
                throw cancelled
            } catch (error: Exception) {
                updateDownloadError = error.message ?: "下载 Zygisk 模块失败"
                updateDownloadText = ""
                updateDownloadProgress = null
            } finally {
                updateDownloading = false
            }
        }
    }

    fun task(message: String? = null, action: suspend () -> Unit) {
        if (busy) return
        scope.launch {
            busy = true
            try {
                action()
                if (message != null) notice = message
            } catch (error: CancellationException) { throw error }
            catch (error: Exception) {
                lastError = error.message ?: error.javaClass.simpleName
                AppLogger.e("ManagerState", "task failed: $lastError", error)
                notice = when {
                    lastError.contains("rules changed") -> "规则已被其他操作修改，请刷新后再保存"
                    lastError.contains("directory is unavailable") -> "目录尚未创建或不可访问"
                    lastError.contains("cannot open export roots") -> "来源目录不存在或不可访问，请先在文件页检查"
                    lastError.contains("cannot connect") || lastError.contains("not connected") -> "服务未连接，请先在概览页连接服务"
                    else -> "操作未完成：$lastError"
                }
            } finally { busy = false }
        }
    }

    suspend fun initialize() {
        local = withContext(Dispatchers.IO) {
            try { store.openRead().use { ManagerBackup.parseFrom(it) }.also(ManagerValidation::backup) }
            catch (error: Exception) {
                AppLogger.w("ManagerState", "cannot load local config, using defaults", error)
                ManagerBackup.newBuilder().setFormatVersion(1).build()
            }
        }
        if (local.folderTemplatesCount == 0) {
            runCatching {
                val seeded = local.toBuilder().addAllFolderTemplates(LocalRules.googleStandardTemplates()).build()
                persist(seeded)
            }
        }
        scope.launch { runCatching { NewAppAutomation.sync(context, local.newAppDefaults.enabled) } }
        if (!appsLoaded) {
            scope.launch { runCatching { loadApps() } }
        }
        busy = true
        try {
            try { loadConnected() }
            catch (_: IOException) { startAndConnect(restart = false) }
        }
        catch (error: CancellationException) { throw error }
        catch (error: Exception) {
            connected = false
            lastError = error.message ?: "服务未连接"
            AppLogger.w("ManagerState", "initial connection unavailable: $lastError", error)
        }
        finally { busy = false }
        val configured = settings.takeUnless { it == ManagerSettings.getDefaultInstance() } ?: local.settings
        if (configured.updateCheckOnLaunch) {
            val repo = UpdateChecker.effectiveRepository(configured.updateRepository)
            scope.launch {
                runCatching { performUpdateCheck(repo, configured.updateChannel == 1, silent = true) }
                    .onFailure { updateError = it.message ?: "检查更新失败" }
            }
        }
    }

    fun ensureIconsForPackages(packages: Collection<String>) {
        val missing = packages.asSequence()
            .filter { it.isNotBlank() && it !in appIcons }
            .distinct()
            .take(48)
            .toList()
        if (missing.isEmpty()) return
        scope.launch {
            val loaded = withContext(Dispatchers.IO) {
                val pm = context.packageManager
                buildMap<String, ImageBitmap> {
                    for (pkg in missing) {
                        val icon = runCatching {
                            pm.getApplicationInfo(pkg, 0).loadIcon(pm).toBitmap(96, 96).asImageBitmap()
                        }.getOrNull()
                        if (icon != null) put(pkg, icon)
                    }
                }
            }
            if (loaded.isNotEmpty()) {
                appIcons = appIcons + loaded
                if (apps.isNotEmpty()) apps = mergeAppIcons(apps, loaded)
            }
        }
    }

    internal suspend fun prepareAppList() {
        if (!appsLoaded) loadApps()
        if (appListUserId != userId) return
        val selectedUser = context.getSharedPreferences("app-list", Context.MODE_PRIVATE).getInt("user", userId)
        if (selectedUser == userId) return
        try { loadAppUser(selectedUser) }
        catch (error: CancellationException) { throw error }
        catch (_: Exception) { notice = "所选用户暂不可用，已显示当前用户的应用" }
    }

    suspend fun loadApps() = appLoadLock.withLock {
        appsLoading = true
        try {
            val pm = context.packageManager
            val localeTag = Locale.getDefault().toLanguageTag()
            val labelPrefs = context.getSharedPreferences("app-label-cache", Context.MODE_PRIVATE)
            val cachedLocale = labelPrefs.getString("__locale__", null)
            val labelCache: Map<String, String> = if (cachedLocale == localeTag) {
                labelPrefs.all.mapNotNull { (k, v) -> (v as? String)?.let { k to it } }.toMap()
            } else {
                emptyMap()
            }
            data class RawPkg(
                val app: ApplicationInfo,
                val lastUpdateTime: Long,
                val system: Boolean,
                val requestsStorage: Boolean,
                val sharedUserId: String,
                val cachedLabel: String?,
            )
            val rawList = withContext(Dispatchers.IO) {
                pm.getInstalledPackages(android.content.pm.PackageManager.GET_PERMISSIONS).mapNotNull { info ->
                    val app = info.applicationInfo ?: return@mapNotNull null
                    if (app.uid / 100000 != userId) return@mapNotNull null
                    val entry = labelCache[app.packageName]
                    val sep = entry?.indexOf('|') ?: -1
                    val hit = if (sep > 0 && entry!!.substring(0, sep).toLongOrNull() == info.lastUpdateTime) {
                        entry.substring(sep + 1)
                    } else null
                    RawPkg(
                        app = app,
                        lastUpdateTime = info.lastUpdateTime,
                        system = app.flags and ApplicationInfo.FLAG_SYSTEM != 0,
                        requestsStorage = info.requestedPermissions?.any { it in storagePermissions } == true,
                        sharedUserId = info.sharedUserId.orEmpty(),
                        cachedLabel = hit,
                    )
                }
            }
            val missingUser = rawList.filter { !it.system && it.cachedLabel == null }
            val resolvedUserLabels: Map<String, String> = if (missingUser.isEmpty()) {
                emptyMap()
            } else {
                withContext(Dispatchers.IO) {
                    coroutineScope {
                        val chunkSize = ((missingUser.size + 3) / 4).coerceAtLeast(1)
                        missingUser.chunked(chunkSize).map { chunk ->
                            async {
                                chunk.associate { item ->
                                    val label = runCatching { item.app.loadLabel(pm).toString() }
                                        .getOrDefault(item.app.packageName)
                                    item.app.packageName to label
                                }
                            }
                        }.awaitAll().fold(HashMap<String, String>(missingUser.size)) { acc, part ->
                            acc.putAll(part); acc
                        }
                    }
                }
            }
            if (resolvedUserLabels.isNotEmpty() || cachedLocale != localeTag) {
                val updateTimes = missingUser.associate { it.app.packageName to it.lastUpdateTime }
                scope.launch(Dispatchers.IO) {
                    val editor = labelPrefs.edit()
                    if (cachedLocale != localeTag) {
                        editor.clear()
                        editor.putString("__locale__", localeTag)
                    }
                    for ((pkg, label) in resolvedUserLabels) {
                        val ts = updateTimes[pkg] ?: 0L
                        editor.putString(pkg, "$ts|$label")
                    }
                    editor.apply()
                }
            }
            val installed = rawList.map { item ->
                val name = item.cachedLabel
                    ?: resolvedUserLabels[item.app.packageName]
                    ?: item.app.nonLocalizedLabel?.toString()?.takeIf { it.isNotBlank() }
                    ?: item.app.packageName
                LoadedApp(item.app, name, item.system, item.requestsStorage, item.sharedUserId)
            }.sortedWith(compareBy<LoadedApp> { it.name.lowercase() }.thenBy { it.info.packageName })

            val cachedIcons = appIcons
            apps = installed.map { loaded ->
                ManagedApp(loaded.name, loaded.info.packageName, loaded.info.uid, loaded.system, cachedIcons[loaded.info.packageName], loaded.requestsStorage, loaded.sharedUserId)
            }
            appsLoaded = true

            // Resolve uncached system app labels in the background without blocking first render.
            labelLoadJob?.cancel()
            val missingSystem = rawList.filter { it.system && it.cachedLabel == null }
            if (missingSystem.isNotEmpty()) {
                labelLoadJob = scope.launch {
                    val updatedLabels = withContext(Dispatchers.IO) {
                        coroutineScope {
                            val chunkSize = ((missingSystem.size + 3) / 4).coerceAtLeast(1)
                            missingSystem.chunked(chunkSize).map { chunk ->
                                async {
                                    chunk.associate { item ->
                                        val label = runCatching { item.app.loadLabel(pm).toString() }
                                            .getOrDefault(item.app.packageName)
                                        item.app.packageName to label
                                    }
                                }
                            }.awaitAll().fold(HashMap<String, String>(missingSystem.size)) { acc, part ->
                                acc.putAll(part); acc
                            }
                        }
                    }
                    if (updatedLabels.isNotEmpty()) {
                        apps = apps.map { existing ->
                            updatedLabels[existing.packageName]?.let { existing.copy(name = it) } ?: existing
                        }.sortedWith(compareBy<ManagedApp> { it.name.lowercase() }.thenBy { it.packageName })
                        val updateTimes = missingSystem.associate { it.app.packageName to it.lastUpdateTime }
                        withContext(Dispatchers.IO) {
                            val editor = labelPrefs.edit().putString("__locale__", localeTag)
                            for ((pkg, label) in updatedLabels) {
                                editor.putString(pkg, "${updateTimes[pkg] ?: 0L}|$label")
                            }
                            editor.apply()
                        }
                    }
                }
            }

            // Preload user app icons concurrently; system app icons load on demand via ensureIconsForPackages.
            iconLoadJob?.cancel()
            val userApps = installed.filter { !it.system }
            iconLoadJob = scope.launch {
                for (batch in userApps.chunked(24)) {
                    val toDecode = batch.filter { it.info.packageName !in appIcons }
                    if (toDecode.isEmpty()) continue
                    val icons = withContext(Dispatchers.IO) {
                        coroutineScope {
                            val chunkSize = ((toDecode.size + 3) / 4).coerceAtLeast(1)
                            toDecode.chunked(chunkSize).map { chunk ->
                                async {
                                    buildMap<String, ImageBitmap> {
                                        for (loaded in chunk) {
                                            val bmp = runCatching {
                                                loaded.info.loadIcon(pm).toBitmap(96, 96).asImageBitmap()
                                            }.getOrNull()
                                            if (bmp != null) put(loaded.info.packageName, bmp)
                                        }
                                    }
                                }
                            }.awaitAll().fold(HashMap<String, ImageBitmap>(toDecode.size)) { acc, part ->
                                acc.putAll(part); acc
                            }
                        }
                    }
                    if (icons.isNotEmpty()) {
                        appIcons = appIcons + icons
                        apps = mergeAppIcons(apps, icons)
                    }
                }
            }
        } finally { appsLoading = false }
    }

    fun installStandardTemplates() = task {
        val existingIds = local.folderTemplatesList.map { it.id }.toSet()
        val toAdd = LocalRules.googleStandardTemplates().filter { it.id !in existingIds }
        if (toAdd.isEmpty()) {
            notice = "Android 标准目录模板已全部存在"
            return@task
        }
        persist(local.toBuilder().addAllFolderTemplates(toAdd).build())
        notice = "已添加 ${toAdd.size} 个 Android 标准目录模板"
    }

    internal suspend fun persist(value: ManagerBackup) {
        ManagerValidation.backup(value)
        NewAppAutomation.configurationLock.withLock {
            withContext(Dispatchers.IO) {
                val out = store.startWrite()
                try { value.writeTo(out); store.finishWrite(out) }
                catch (error: Exception) { store.failWrite(out); throw error }
            }
            local = value
        }
    }

    private suspend fun loadConnected() {
        val status = client.call(MsgType.MSG_GET_STATUS) { ServiceStatus.parseFrom(it.payload) }
        daemonVersion = status.daemonVersion
        require(ManagerValidation.isSupportedDaemonVersion(status.daemonVersion)) { "服务版本较旧，请在设置中重启服务" }
        coroutineScope {
            val rulesRequest = async { client.call(MsgType.MSG_MANAGER_RULES) { ManagerRules.parseFrom(it.payload) } }
            val runtimeRequest = async { client.call(MsgType.MSG_MANAGER_RUNTIME) { ManagerRuntime.parseFrom(it.payload) } }
            val exportRequest = async { client.exportStatus() }
            val monitorRequest = async { client.monitorStatus() }
            val tasksRequest = async { client.call(MsgType.MSG_MANAGER_FILE_TASKS) { ManagerFileTasks.parseFrom(it.payload) } }
            val settingsRequest = async { client.call(MsgType.MSG_MANAGER_SETTINGS) { ManagerSettings.parseFrom(it.payload) } }
            val historyRequest = async { queryHistory(false) }
            rules = rulesRequest.await()
            runtime = runtimeRequest.await()
            exporter = exportRequest.await()
            monitor = monitorRequest.await()
            fileTasks = tasksRequest.await()
            val loadedSettings = settingsRequest.await()
            val preservedTheme = if (loadedSettings.themeMode == 0 && local.settings.themeMode == 3) 3 else loadedSettings.themeMode
            val preservedAccent = if (loadedSettings.accentColor == 0 && local.settings.accentColor != 0) local.settings.accentColor else loadedSettings.accentColor
            val startupPrefs = context.getSharedPreferences("startup", Context.MODE_PRIVATE)
            val needsBootDefault = !loadedSettings.startAtBoot &&
                (loadedSettings.managerUid == 0 || !startupPrefs.getBoolean("boot_default_initialized", false))
            settings = loadedSettings.toBuilder()
                .setThemeMode(preservedTheme)
                .setAccentColor(preservedAccent)
                .apply { if (needsBootDefault) startAtBoot = true }
                .build()
            if (loadedSettings.managerUid != Process.myUid() || needsBootDefault) {
                settings = saveDaemonSettings(settings)
                persist(local.toBuilder().setSettings(settings.toBuilder().setNotifyNewApps(local.settings.notifyNewApps)).build())
                startupPrefs.edit().putBoolean("boot_default_initialized", true).apply()
            } else if (!startupPrefs.getBoolean("boot_default_initialized", false)) {
                startupPrefs.edit().putBoolean("boot_default_initialized", true).apply()
            }
            historyRequest.await()
        }
        connected = true
        lastError = ""
        if (notice.contains("cannot connect") || notice == "服务未连接") notice = ""
        AppLogger.i(
            "ManagerState",
            "connected daemon=$daemonVersion moduleInstalled=${rules.moduleInstalled} moduleVersion=${rules.moduleVersion.trim()}",
        )
        val refreshed = rules.rulesList.map { rule ->
            if (rule.policy.userId == userId) rule.toBuilder().setPolicy(LocalRules.refreshTemplates(rule.policy, local.folderTemplatesList)).build()
            else rule
        }
        if (refreshed != rules.rulesList) writeRules(refreshed)
    }

    fun connect(restart: Boolean = false) = task("服务已连接") {
        connected = false
        if (!restart) {
            try { loadConnected(); return@task } catch (_: IOException) { }
        }
        startAndConnect(restart)
    }

    private suspend fun startAndConnect(restart: Boolean) {
        if (restart) {
            check(withContext(Dispatchers.IO) { DaemonLauncher.stop() }) { "无法停止旧服务，请检查 root 授权" }
            delay(800)
        }
        check(withContext(Dispatchers.IO) { DaemonLauncher.start(context, Process.myUid()) }) { "未获得 root 授权，或服务无法启动。请在 KernelSU/Magisk 中授权本应用；Magisk 31.1 请先在“超级用户”中添加本应用" }
        var last: Exception? = null
        repeat(10) {
            try { loadConnected(); return }
            catch (error: IOException) { last = error; delay(300) }
        }
        throw last ?: IOException("服务启动后未响应")
    }

    fun stopService() = task("隔离服务已停止") {
        AppLogger.i("ManagerState", "stopping daemon by user request")
        check(withContext(Dispatchers.IO) { DaemonLauncher.stop() }) { "无法停止服务，请检查 root 授权" }
        connected = false
        daemonVersion = "—"
        ping = "尚未检测"
        rules = ManagerRules.getDefaultInstance()
        runtime = ManagerRuntime.getDefaultInstance()
        exporter = ExportControlReply.getDefaultInstance()
        monitor = MonitorControlReply.getDefaultInstance()
    }

    suspend fun poll() {
        newAppStatus = NewAppAutomation.status(context)
        if (!connected || busy) return
        try {
            val now = android.os.SystemClock.elapsedRealtime()
            if (now - runtimePollAt >= 5000) {
                runtime = client.call(MsgType.MSG_MANAGER_RUNTIME) { ManagerRuntime.parseFrom(it.payload) }
                runtimePollAt = now
            }
            val generation = NewAppAutomation.generation(context)
            if (generation != newAppGeneration) {
                rules = client.call(MsgType.MSG_MANAGER_RULES) { ManagerRules.parseFrom(it.payload) }
                if (appsLoaded) loadApps()
                newAppGeneration = generation
            }
            exporter = client.exportStatus()
            monitor = client.monitorStatus()
            val wasRunning = fileTasks.tasksList.any { it.running }
            fileTasks = client.call(MsgType.MSG_MANAGER_FILE_TASKS) { ManagerFileTasks.parseFrom(it.payload) }
            if (wasRunning && fileTasks.tasksList.none { it.running }) {
                fileRefresh++
                val scanPaths = fileTasks.tasksList
                    .filter { it.committed && it.targetPath.startsWith("/storage/emulated/") }
                    .map { it.targetPath }
                    .distinct()
                    .toTypedArray()
                if (scanPaths.isNotEmpty()) {
                    android.media.MediaScannerConnection.scanFile(context, scanPaths, null, null)
                }
            }
            if (historyLive) queryHistory(false)
        } catch (_: IOException) { connected = false }
    }

    fun refresh() = task("状态已更新") {
        loadConnected()
        if (appsLoaded) loadApps()
        if (appsLoaded && appListUserId != userId) loadAppUser(appListUserId)
    }
    fun ruleFor(app: ManagedApp): ManagerRule? = rules.rulesList.firstOrNull { it.policy.packageName == app.packageName && it.policy.userId == app.uid / 100000 }
    fun processes(app: ManagedApp) = runtime.processesList.filter { it.uid == app.uid && it.packageName == app.packageName }
    fun policyFor(app: ManagedApp): IsolationPolicy = ruleFor(app)?.policy ?: IsolationPolicy.newBuilder()
        .setPackageName(app.packageName)
        .setUserId(app.uid / 100000)
        .setStorageLocation(StorageLocation.STORAGE_LOCATION_EXTERNAL_DATA)
        .setProvider(defaultProviderPolicy())
        .build()
    fun isolatedRoot(app: ManagedApp) = LocalRules.root(policyFor(app))

    fun saveApp(app: ManagedApp, enabled: Boolean, dirs: List<String>, templateIds: Collection<String> = policyFor(app).templateIdsList,
                onResult: ((String?) -> Unit)? = null) = task {
        try {
            check(connected) { "服务未连接" }
            val policy = LocalRules.expand(policyFor(app).toBuilder().clearWhitelistDirs().addAllWhitelistDirs(dirs)
                .clearDirectWhitelistDirs().addAllDirectWhitelistDirs(dirs).clearTemplateIds().addAllTemplateIds(templateIds.sorted()).build(), local.folderTemplatesList)
            val stopped = savePolicyNow(app, enabled, policy)
            notice = when {
                stopped && enabled -> "目录与规则已保存，目标应用已停止；下次打开时生效"
                stopped -> "配置已保存，目标应用已停止；再次开启后于下次打开时生效"
                enabled -> "目录与规则已保存；未能自动停止目标应用，请手动重新打开"
                else -> "配置已保存；未能自动停止目标应用，请手动重新打开"
            }
            onResult?.invoke(null)
        } catch (cancelled: CancellationException) { throw cancelled }
        catch (error: Exception) {
            val reason = error.message ?: "保存失败"
            onResult?.invoke(if (reason.contains("rules changed")) "规则已被其他操作修改，刷新配置后重试" else reason)
            throw error
        }
    }

    fun forceStopApp(app: ManagedApp) = task {
        val stopped = withContext(Dispatchers.IO) {
            DaemonLauncher.forceStopPackages(listOf(app.packageName), app.uid / 100000)
        }
        if (connected) {
            runCatching { runtime = client.call(MsgType.MSG_MANAGER_RUNTIME) { ManagerRuntime.parseFrom(it.payload) } }
        }
        notice = if (stopped) "已停止 ${app.name}" else "未能停止 ${app.name}，请检查 root 授权"
    }

    fun batchSetIsolation(targets: List<ManagedApp>, enabled: Boolean, copyPolicyFrom: ManagedApp? = null) = task {
        check(connected) { "服务未连接" }
        val valid = targets.filter { it.uid % 100000 in 10000..19999 }
        require(valid.isNotEmpty()) { "未选择可配置的应用" }
        val userApps = if (valid.first().uid / 100000 == userId) apps else otherUserApps
        val sharedBase = if (enabled && copyPolicyFrom != null) policyFor(copyPolicyFrom) else null
        var updated = rules.rulesList
        val stopByUser = LinkedHashMap<Int, LinkedHashSet<String>>()
        for (app in valid) {
            val current = sharedBase ?: policyFor(app)
            val dirs = if (current.templateIdsCount > 0) current.directWhitelistDirsList else current.whitelistDirsList
            val policy = LocalRules.expand(
                current.toBuilder()
                    .clearWhitelistDirs().addAllWhitelistDirs(dirs)
                    .clearDirectWhitelistDirs().addAllDirectWhitelistDirs(dirs)
                    .build(),
                local.folderTemplatesList,
            )
            ManagerValidation.policy(policy)
            val appUserId = app.uid / 100000
            val affected = sharedUidMembers(userApps.ifEmpty { listOf(app) }, app)
            updated = updated.filterNot { it.uid == app.uid && it.policy.userId == appUserId } +
                affected.map { member ->
                    ManagerRule.newBuilder().setUid(member.uid).setDisabled(!enabled)
                        .setPolicy(policy.toBuilder().setPackageName(member.packageName).setUserId(appUserId)).build()
                }
            stopByUser.getOrPut(appUserId) { LinkedHashSet() }.addAll(affected.map(ManagedApp::packageName))
        }
        writeRules(updated)
        withContext(Dispatchers.IO) {
            for ((uidUser, pkgs) in stopByUser) DaemonLauncher.forceStopPackages(pkgs.toList(), uidUser)
        }
        notice = when {
            enabled && copyPolicyFrom != null -> "已为 ${valid.size} 个关联应用开启隔离并应用相同配置"
            enabled -> "已为 ${valid.size} 个应用开启隔离"
            else -> "已为 ${valid.size} 个应用取消隔离"
        }
    }

    fun batchApplyTemplates(targets: List<ManagedApp>, templateIds: Collection<String>, enableIsolation: Boolean = true) = task {
        check(connected) { "服务未连接" }
        val valid = targets.filter { it.uid % 100000 in 10000..19999 }
        require(valid.isNotEmpty()) { "未选择可配置的应用" }
        require(templateIds.isNotEmpty()) { "请至少选择一个目录模板" }
        val userApps = if (valid.first().uid / 100000 == userId) apps else otherUserApps
        var updated = rules.rulesList
        val stopByUser = LinkedHashMap<Int, LinkedHashSet<String>>()
        for (app in valid) {
            val existingRule = ruleFor(app)
            val current = policyFor(app)
            val dirs = if (current.templateIdsCount > 0) current.directWhitelistDirsList else current.whitelistDirsList
            val mergedTemplates = (current.templateIdsList + templateIds).distinct().sorted()
            val policy = LocalRules.expand(
                current.toBuilder()
                    .clearWhitelistDirs().addAllWhitelistDirs(dirs)
                    .clearDirectWhitelistDirs().addAllDirectWhitelistDirs(dirs)
                    .clearTemplateIds().addAllTemplateIds(mergedTemplates)
                    .build(),
                local.folderTemplatesList,
            )
            ManagerValidation.policy(policy)
            val enabled = enableIsolation || (existingRule != null && !existingRule.disabled)
            val appUserId = app.uid / 100000
            val affected = sharedUidMembers(userApps.ifEmpty { listOf(app) }, app)
            updated = updated.filterNot { it.uid == app.uid && it.policy.userId == appUserId } +
                affected.map { member ->
                    ManagerRule.newBuilder().setUid(member.uid).setDisabled(!enabled)
                        .setPolicy(policy.toBuilder().setPackageName(member.packageName).setUserId(appUserId)).build()
                }
            stopByUser.getOrPut(appUserId) { LinkedHashSet() }.addAll(affected.map(ManagedApp::packageName))
        }
        writeRules(updated)
        withContext(Dispatchers.IO) {
            for ((uidUser, pkgs) in stopByUser) DaemonLauncher.forceStopPackages(pkgs.toList(), uidUser)
        }
        notice = "已为 ${valid.size} 个应用套用 ${templateIds.size} 个模板"
    }

    fun allowFolderFromMonitor(app: ManagedApp, relativeDir: String) = task {
        check(connected) { "服务未连接" }
        val rule = ruleFor(app)
        val current = policyFor(app)
        val directDirs = (if (current.templateIdsCount > 0) current.directWhitelistDirsList else current.whitelistDirsList).toMutableList()
        if (relativeDir in current.whitelistDirsList) {
            notice = "目录 $relativeDir 已在放行列表中"
            return@task
        }
        directDirs += relativeDir
        val policy = LocalRules.expand(
            current.toBuilder()
                .clearWhitelistDirs().addAllWhitelistDirs(directDirs)
                .clearDirectWhitelistDirs().addAllDirectWhitelistDirs(directDirs)
                .build(),
            local.folderTemplatesList,
        )
        val enabled = rule != null && !rule.disabled
        val stopped = savePolicyNow(app, enabled, policy)
        notice = if (stopped) "已放行 $relativeDir，${app.name} 已停止并在下次打开时生效" else "已放行 $relativeDir，重新打开 ${app.name} 后生效"
    }

    internal suspend fun savePolicyNow(app: ManagedApp, enabled: Boolean, rawPolicy: IsolationPolicy, config: ManagerBackup = local): Boolean {
        val policy = rawPolicy
        ManagerValidation.policy(policy)
        val before = policyFor(app)
        val previous = rules.rulesList
        var oldSettings = settings
        var next = config
        var boot: ManagerSettings? = null
        if (LocalRules.root(before) != LocalRules.root(policy)) {
            exporter = client.exportStatus()
            monitor = client.monitorStatus()
            check(!exporter.metrics.running && !monitor.metrics.running) { "更改隔离位置前请先停止导出和监视" }
            next = LocalRules.moveStoragePaths(config, before, policy)
            val activeSettings = client.call(MsgType.MSG_MANAGER_SETTINGS) { ManagerSettings.parseFrom(it.payload) }
            settings = activeSettings
            oldSettings = activeSettings
            val bootPaths = ManagerBackup.newBuilder().setExportConfig(activeSettings.exportConfig)
                .setMonitorConfig(activeSettings.monitorConfig).build()
            val mapped = LocalRules.moveStoragePaths(bootPaths, before, policy)
            if (mapped.exportConfig != bootPaths.exportConfig || mapped.monitorConfig != bootPaths.monitorConfig) {
                ManagerValidation.backup(mapped.toBuilder().setFormatVersion(1).build())
                boot = activeSettings.toBuilder().setExportConfig(mapped.exportConfig).setMonitorConfig(mapped.monitorConfig).build()
                next = next.toBuilder().setSettings(boot.toBuilder().setNotifyNewApps(next.settings.notifyNewApps)).build()
            }
        }
        ManagerValidation.backup(next)
        val userApps = if (app.uid / 100000 == userId) apps else otherUserApps
        val affectedApps = sharedUidMembers(userApps.ifEmpty { listOf(app) }, app)
        val updated = previous.filterNot { it.uid == app.uid && it.policy.userId == app.uid / 100000 } +
            affectedApps.map { member ->
                ManagerRule.newBuilder().setUid(member.uid).setDisabled(!enabled)
                    .setPolicy(policy.toBuilder().setPackageName(member.packageName).setUserId(app.uid / 100000)).build()
            }
        withContext(kotlinx.coroutines.NonCancellable) {
            saveRuleFile(updated)
            var bootSaved = false
            try {
                boot?.let {
                    settings = client.call(MsgType.MSG_MANAGER_SAVE_SETTINGS, it) { reply -> ManagerSettings.parseFrom(reply.payload) }
                    bootSaved = true
                }
                if (next != local) persist(next)
            } catch (error: Exception) {
                if (bootSaved) runCatching {
                    settings = client.call(MsgType.MSG_MANAGER_SAVE_SETTINGS, oldSettings) { ManagerSettings.parseFrom(it.payload) }
                }.onFailure(error::addSuppressed)
                runCatching { saveRuleFile(previous) }.onFailure(error::addSuppressed)
                throw error
            }
        }
        runtime = client.call(MsgType.MSG_MANAGER_RUNTIME) { ManagerRuntime.parseFrom(it.payload) }
        if (enabled) {
            val normalizedSaved = policy.toBuilder().setPackageName("").setUserId(0).build()
            val unsynced = findRelatedAppsForIsolation(app, userApps.ifEmpty { listOf(app) }, updated)
                .filter { cand ->
                    cand.app.uid != app.uid && updated.any { r ->
                        r.policy.packageName == cand.app.packageName &&
                            r.policy.userId == cand.app.uid / 100000 &&
                            !r.disabled &&
                            r.policy.toBuilder().setPackageName("").setUserId(0).build() != normalizedSaved
                    }
                }
            if (unsynced.isNotEmpty()) {
                pendingPolicySync = app to unsynced
            }
        }
        return withContext(Dispatchers.IO) {
            DaemonLauncher.forceStopPackages(affectedApps.map(ManagedApp::packageName), app.uid / 100000)
        }
    }

    internal suspend fun writeRules(updated: List<ManagerRule>) {
        saveRuleFile(updated)
        runtime = client.call(MsgType.MSG_MANAGER_RUNTIME) { ManagerRuntime.parseFrom(it.payload) }
    }

    private suspend fun saveRuleFile(updated: List<ManagerRule>) {
        check(connected) { "服务未连接" }
        updated.forEach(ManagerValidation::rule)
        ManagerValidation.requireRuleFormatSupport(rules, updated)
        rules = client.call(MsgType.MSG_MANAGER_SAVE_RULES, ManagerSaveRules.newBuilder()
            .setExpectedRaw(rules.raw).addAllRules(updated).build()) { ManagerRules.parseFrom(it.payload) }
    }

    private suspend fun syncExportBootSettings(next: ManagerBackup) {
        if (!connected || !settings.restoreExport) return
        val request = if (next.exportConfig.rulesCount == 0) {
            startupSettings(settings.toBuilder().setRestoreExport(false).build(), next, Process.myUid())
        } else {
            startupSettings(settings, next, Process.myUid())
        }
        settings = saveDaemonSettings(request.toBuilder().setNotifyNewApps(local.settings.notifyNewApps).build())
    }

    fun saveExport(rule: ExportRule, index: Int? = null) = task("导出规则已保存") {
        check(!exporter.metrics.running) { "请先停止导出，再编辑规则" }
        val builder = local.exportConfig.toBuilder()
        if (index == null) builder.addRules(rule) else builder.setRules(index, rule)
        val config = builder.build()
        ManagerValidation.exports(config)
        val next = local.toBuilder().setExportConfig(config).build()
        syncExportBootSettings(next)
        persist(next)
    }

    fun deleteExport(index: Int) = task("导出规则已删除") {
        check(!exporter.metrics.running) { "请先停止导出，再删除规则" }
        val next = local.toBuilder().setExportConfig(local.exportConfig.toBuilder().removeRules(index)).build()
        syncExportBootSettings(next)
        persist(next)
    }

    fun toggleExport() = task {
        if (exporter.metrics.running) {
            exporter = client.stopExport()
            notice = "文件导出已停止"
        } else {
            require(local.exportConfig.rulesCount > 0) { "请先添加导出规则" }
            val started = client.startExport(local.exportConfig)
            exporter = started
            check(started.ok && started.metrics.running) {
                started.error.ifEmpty { started.metrics.lastError.ifEmpty { "文件导出未能启动" } }
            }
            notice = "文件导出已启动"
        }
    }

    fun startMonitor(config: MonitorConfig) = task("文件监视已启动") {
        val unavailable = monitorUnavailableReason(connected, rules.moduleInstalled, rules.moduleDisabled)
        check(unavailable == null) { unavailable.orEmpty() }
        require(config.rootsCount > 0) { "请先选择监视目录" }
        require(config.rootsList.all { root -> ManagerValidation.absolute(root) &&
            (ManagerValidation.within(publicRoot, root) || ManagerValidation.within("/data/adb/storage-isolation/isolated/$userId", root) || apps.any { app -> ManagerValidation.within(isolatedRoot(app), root) }) }) { "仅支持当前用户的公共存储和应用隔离目录" }
        monitor = client.startMonitor(config)
        check(monitor.ok && monitor.metrics.running) { monitor.error.ifEmpty { "监视未能启动，请检查模块和服务状态" } }
        persist(local.toBuilder().setMonitorConfig(config).build())
        historyLive = true
        queryHistory(false)
        logGap = false
    }

    fun stopMonitor() = task("文件监视已停止") {
        monitor = client.stopMonitor()
        check(monitor.ok && !monitor.metrics.running) { monitor.error.ifEmpty { "监视未能停止" } }
    }
    fun startDefaultMonitor() {
        val config = local.monitorConfig
        startMonitor(if (config.rootsCount > 0) config else config.toBuilder().addRoots(publicRoot).build())
    }
    private suspend fun queryHistory(more: Boolean) {
        val request = local.monitorFilter.toBuilder().setLimit(100)
            .setBeforeSequence(if (more) logs.lastOrNull()?.sequence ?: 0 else 0).build()
        val reply = client.call(MsgType.MSG_MONITOR_HISTORY, request) { MonitorReadReply.parseFrom(it.payload) }
        logs = if (more) (logs + reply.recordsList).distinctBy { it.sequence }.take(4096) else reply.recordsList
        historyMore = reply.hasMore && logs.size < 4096
        logGap = reply.gap
    }
    fun monitorHistory(more: Boolean = false) = task {
        historyLive = !more
        queryHistory(more)
    }
    fun loadAllMonitorHistory() {
        if (!connected || !historyMore || busy) return
        task {
            historyLive = false
            var pages = 0
            while (historyMore && logs.size < 4096 && pages < 40) {
                val before = logs.size
                queryHistory(true)
                if (logs.size <= before) break
                pages++
            }
        }
    }
    fun monitorFilter(filter: MonitorReadRequest) = task("筛选条件已应用") {
        persist(local.toBuilder().setMonitorFilter(filter.toBuilder().clearBeforeSequence().clearAfterSequence()).build())
        historyLive = true
        queryHistory(false)
    }
    fun clearMonitorHistory() = task("全部监视记录已清除") {
        monitor = client.call(MsgType.MSG_MONITOR_CLEAR) { MonitorControlReply.parseFrom(it.payload) }
        logs = emptyList(); historyMore = false; logGap = false; historyLive = true
    }

    fun loadFiles(app: ManagedApp?, shared: Boolean, relative: String, offset: Int = 0) {
        fileJob?.cancel()
        val generation = ++fileGeneration
        fileJob = scope.launch {
            filesLoading = true
            fileError = ""
            if (offset == 0) files = ManagerFiles.getDefaultInstance()
            try {
                val result = client.call(MsgType.MSG_MANAGER_FILES, fileScope(app, shared, relative).toBuilder().setOffset(offset).build()) { ManagerFiles.parseFrom(it.payload) }
                if (generation != fileGeneration) return@launch
                files = if (offset == 0) result else result.toBuilder().clearEntries().addAllEntries(
                    (files.entriesList + result.entriesList).distinctBy { it.name }).build()
            } catch (error: IOException) {
                fileError = "目录尚未创建或无法读取，请确认服务已连接，应用已启动过。"
                lastError = error.message ?: "目录读取失败"
                if (offset == 0) files = ManagerFiles.getDefaultInstance()
            } finally { if (generation == fileGeneration) filesLoading = false }
        }
    }

    fun previewFile(app: ManagedApp?, shared: Boolean, path: String) = task {
        if (mediaPreviewType(path) != null) {
            mediaPreview = fileScope(app, shared, path)
            return@task
        }
        val result = client.call(MsgType.MSG_MANAGER_FILES, fileScope(app, shared, path).toBuilder().setPreview(true).build()) {
            ManagerFiles.parseFrom(it.payload)
        }
        preview = if (result.preview.toByteArray().any { it == 0.toByte() }) "这是二进制文件，无法作为文本预览。" else
            result.preview.toStringUtf8().ifEmpty { "（空文件）" } + if (result.truncated) "\n\n仅显示前 64 KiB。" else ""
    }

    fun testConnection() = task {
        val started = System.currentTimeMillis()
        client.call(MsgType.MSG_PING, Ping.newBuilder().setClientTimeMs(started).build()) { Pong.parseFrom(it.payload) }
        ping = "${System.currentTimeMillis() - started} ms"
        notice = "连接正常，往返 $ping"
    }

    private suspend fun saveDaemonSettings(request: ManagerSettings): ManagerSettings {
        val reply = try {
            client.call(MsgType.MSG_MANAGER_SAVE_SETTINGS, request) { ManagerSettings.parseFrom(it.payload) }
        } catch (error: IOException) {
            if (request.themeMode > 2 && error.message?.contains("invalid presentation setting") == true) {
                client.call(
                    MsgType.MSG_MANAGER_SAVE_SETTINGS,
                    request.toBuilder().setThemeMode(0).build(),
                ) { ManagerSettings.parseFrom(it.payload) }
            } else {
                throw error
            }
        }
        val builder = reply.toBuilder()
        if (request.themeMode > 2 && reply.themeMode != request.themeMode) {
            builder.setThemeMode(request.themeMode)
        }
        if (request.accentColor != 0 && reply.accentColor != request.accentColor) {
            builder.setAccentColor(request.accentColor)
        }
        return builder.build()
    }

    fun saveSettings(value: ManagerSettings) = task("启动设置已保存") {
        val request = startupSettings(value, local, Process.myUid()).toBuilder().setNotifyNewApps(value.notifyNewApps).build()
        settings = saveDaemonSettings(request)
        persist(local.toBuilder().setSettings(settings.toBuilder().setNotifyNewApps(local.settings.notifyNewApps)).build())
        context.getSharedPreferences("startup", Context.MODE_PRIVATE).edit().putBoolean("boot_default_initialized", true).apply()
    }

    fun savePresentationSettings(value: ManagerSettings) = task("界面与兼容设置已保存") {
        val next = mergePresentationSettings(value, local)
        if (!connected) {
            persist(next)
            settings = next.settings
            return@task
        }
        val request = startupSettings(next.settings, next, Process.myUid(), requireRestoreTargets = false).toBuilder()
            .setNotifyNewApps(local.settings.notifyNewApps).build()
        settings = saveDaemonSettings(request)
        persist(mergePresentationSettings(settings, local))
    }

    fun checkForUpdates(repository: String, prerelease: Boolean) =
        task { performUpdateCheck(repository, prerelease, silent = false) }

    private suspend fun performUpdateCheck(repository: String, prerelease: Boolean, silent: Boolean = false) {
        val packageInfo = context.packageManager.getPackageInfo(context.packageName, 0)
        val effectiveRepository = UpdateChecker.effectiveRepository(repository)
        updateError = ""
        updateDownloadError = ""
        updateDownloadedApk = null
        updateDownloadText = ""
        updateDownloadProgress = null
        val found = withContext(Dispatchers.IO) {
            UpdateChecker.check(
                effectiveRepository,
                prerelease,
                packageInfo.versionName ?: "0",
            )
        }
        updateInfo = found
        if (found != null) {
            notice = "发现新版本 ${found.version}"
        } else if (!silent) {
            notice = "当前已是最新版本"
        }
    }

    fun setNewAppDefaults(enabled: Boolean, ids: Set<String>) = task("新应用自动配置已保存") {
        check(!enabled || connected) { "请先连接服务" }
        val defaults = NewAppDefaults.newBuilder().setEnabled(enabled).addAllTemplateIds(ids.sorted()).build()
        val next = local.toBuilder().setNewAppDefaults(defaults).setSettings(local.settings.toBuilder().setNotifyNewApps(false)).build()
        persist(next)
        NewAppAutomation.sync(context, enabled)
    }

    fun exportBackup(uri: Uri) = task("配置备份已导出") {
        check(connected) { "请先连接服务，确保备份包含最新隔离规则" }
        rules = client.call(MsgType.MSG_MANAGER_RULES) { ManagerRules.parseFrom(it.payload) }
        val backup = local.toBuilder().setSettings(settings.toBuilder().setNotifyNewApps(local.settings.notifyNewApps))
            .clearRules().addAllRules(rules.rulesList.filter { it.uid / 100000 == userId }).build()
        withContext(Dispatchers.IO) {
            context.contentResolver.openOutputStream(uri, "wt")?.use { backup.writeTo(it) } ?: throw IOException("无法写入所选文件")
        }
    }

    internal fun exportUserRules(uri: Uri) = task("多用户隔离规则已备份") {
        check(connected) { "请先连接服务" }
        rules = client.call(MsgType.MSG_MANAGER_RULES) { ManagerRules.parseFrom(it.payload) }
        val snapshot = UserRuleBackup.snapshot(rules.rulesList)
        withContext(Dispatchers.IO) {
            context.contentResolver.openOutputStream(uri, "wt")?.use { snapshot.writeTo(it) }
                ?: throw IOException("无法写入多用户备份")
        }
    }

    internal fun restoreUserRules(users: Set<Int>) = task {
        check(connected) { "请先连接服务" }
        val backup = userRulePreview ?: return@task
        val selected = backup.rulesList.filter { it.policy.userId in users }
        require(selected.isNotEmpty()) { "请选择要恢复的 Android 用户" }
        loadApps()
        val installed = withContext(Dispatchers.IO) { DaemonLauncher.installedAppUids(users - userId) } +
            (userId to apps.filter { it.uid % 100000 in 10000..19999 }.associate { it.packageName to it.uid })
        val restored = UserRuleBackup.mapRules(selected, installed)
        require(restored.isNotEmpty()) { "所选用户中没有已安装的匹配应用" }
        exporter = client.exportStatus()
        monitor = client.monitorStatus()
        check(!restoreNeedsStop(setOf(RestoreSection.ISOLATION))) { "请先停止导出和监视服务" }
        rules = client.call(MsgType.MSG_MANAGER_RULES) { ManagerRules.parseFrom(it.payload) }
        val merged = UserRuleBackup.merge(rules.rulesList, restored)
        restoreLocalConfiguration(local, local.toBuilder().addAllRules(merged).build(),
            setOf(RestoreSection.ISOLATION), rules.rulesList, userId)
        if (merged != rules.rulesList) writeRules(merged)
        userRulePreview = null
        notice = "已恢复 ${restored.size} 条隔离规则，跳过 ${selected.size - restored.size} 条未匹配的规则"
    }

    fun exportProblemReport(uri: Uri) = task("问题报告已导出") {
        val report = buildString {
            appendLine("Storage Isolation Report")
            append("version=").append(context.packageManager.getPackageInfo(context.packageName, 0).versionName ?: "unknown").appendLine()
            append("device=").append(android.os.Build.BRAND).append(' ').append(android.os.Build.MODEL)
                .append(" (").append(android.os.Build.DEVICE).append(" / ").append(android.os.Build.PRODUCT).append(')').appendLine()
            append("build.fingerprint=").append(android.os.Build.FINGERPRINT).appendLine()
            append("build.display=").append(android.os.Build.DISPLAY).appendLine()
            append("securityPatch=").append(android.os.Build.VERSION.SECURITY_PATCH).appendLine()
            append("abis=").append(android.os.Build.SUPPORTED_ABIS.joinToString(",")).appendLine()
            append("android=").append(android.os.Build.VERSION.RELEASE).append(" / API ").append(android.os.Build.VERSION.SDK_INT).appendLine()
            append("user=").append(userId).appendLine()
            append("connected=").append(connected).appendLine()
            append("daemon=").append(daemonVersion).appendLine()
            append("ping=").append(ping).appendLine()
            append("notice=").append(notice.ifEmpty { lastError }).appendLine()
            append("settings.startAtBoot=").append(settings.startAtBoot).appendLine()
            append("settings.notifyNewApps=").append(local.settings.notifyNewApps).appendLine()
            append("settings.earlyStart=").append(settings.earlyStart).appendLine()
            append("settings.fuseFixer=").append(settings.fuseFixerEnabled).appendLine()
            append("settings.restoreExport=").append(settings.restoreExport).appendLine()
            append("settings.restoreMonitor=").append(settings.restoreMonitor).appendLine()
            append("moduleInstalled=").append(rules.moduleInstalled).appendLine()
            append("moduleDisabled=").append(rules.moduleDisabled).appendLine()
            append("moduleVersion=").append(rules.moduleVersion).appendLine()
            append("exporter.running=").append(exporter.metrics.running).appendLine()
            append("exporter.lastError=").append(exporter.metrics.lastError).appendLine()
            append("monitor.running=").append(monitor.metrics.running).appendLine()
            append("monitor.backend=").append(monitor.metrics.backend).appendLine()
            append("monitor.lastError=").append(monitor.metrics.lastError).appendLine()
            append("folderTemplates=").append(local.folderTemplatesCount).appendLine()
            append("exportRules=").append(local.exportConfig.rulesCount).appendLine()
            append("monitorRoots=").append(local.monitorConfig.rootsCount).appendLine()
            append("installedApps=").append(apps.size).appendLine()
            append("runtimeProcesses=").append(runtime.processesCount).appendLine()
            append("retainedRecords=").append(monitor.metrics.retainedRecords).appendLine()
        }
        withContext(Dispatchers.IO) {
            val crashLogs = AppLogger.readCrashLogs(16 * 1024).trim()
            val managerLogs = AppLogger.readAppLogs(24 * 1024).trim()
            val logs = runCatching { DaemonLauncher.diagnosticLogs(includeModule = true) }
                .getOrElse { "日志获取失败：${it.message}" }
            val fullReport = buildString {
                append(report)
                if (crashLogs.isNotEmpty()) {
                    appendLine()
                    appendLine("[crash logs]")
                    appendLine(crashLogs)
                }
                if (managerLogs.isNotEmpty()) {
                    appendLine()
                    appendLine("[manager logs]")
                    appendLine(managerLogs)
                }
                appendLine()
                appendLine("[diagnostic logs]")
                append(logs)
            }
            context.contentResolver.openOutputStream(uri, "wt")?.use {
                it.write(fullReport.toByteArray(Charsets.UTF_8))
            } ?: throw IOException("无法写入问题报告")
        }
    }

    fun exportMonitorRecords(uri: Uri, records: List<MonitorRecord> = logs) = task("已导出当前列表中的监视记录") {
        check(records.isNotEmpty()) { "当前列表没有可导出的记录" }
        val grouped = groupMonitorRecords(records)
        withContext(Dispatchers.IO) {
            val output = context.contentResolver.openOutputStream(uri, "wt") ?: throw IOException("无法写入监视记录")
            output.bufferedWriter(Charsets.UTF_8).use { writer ->
                writer.appendLine("时间戳（毫秒）\t应用\t操作\t结果\t路径\t目标\t次数")
                for (groupedRecord in grouped) {
                    val record = groupedRecord.record
                    val fields = listOf(record.timestampMs.toString(), record.packageName, operationLabel(record),
                        resultLabel(record), record.path, record.targetPath, groupedRecord.count.toString())
                    writer.appendLine(fields.joinToString("\t") { it.replace("\\", "\\\\").replace("\t", "\\t")
                        .replace("\r", "\\r").replace("\n", "\\n") })
                }
            }
        }
    }

    fun inspectBackup(uri: Uri) = task {
        val backup = withContext(Dispatchers.IO) {
            val bytes = context.contentResolver.openInputStream(uri)?.use { input ->
                val buffer = ByteArray(1024 * 1024 + 1)
                var size = 0
                while (size < buffer.size) {
                    val count = input.read(buffer, size, buffer.size - size)
                    if (count < 0) break
                    size += count
                }
                require(size <= 1024 * 1024) { "备份文件超过 1 MiB" }
                buffer.copyOf(size)
            } ?: throw IOException("无法读取备份")
            ManagerBackup.parseFrom(bytes)
        }
        if (backup.formatVersion == UserRuleBackup.VERSION) {
            UserRuleBackup.validate(backup)
            userRulePreview = backup
            return@task
        }
        ManagerValidation.configurationBackup(backup)
        loadApps()
        val installed = apps.associateBy { it.packageName }
        val mapped = backup.rulesList.mapNotNull { rule -> installed[rule.policy.packageName]?.let { app ->
            rule.toBuilder().setUid(app.uid).setPolicy(rule.policy.toBuilder().setUserId(userId)).build()
        } }
        val sourceUsers = backup.rulesList.map { it.policy.userId } + backup.exportConfig.rulesList.map { it.userId }
        require(sourceUsers.distinct().size <= 1) { "备份混有多个 Android 用户，请使用单用户配置备份" }
        val exports = backup.exportConfig.toBuilder().clearRules()
        for (rule in backup.exportConfig.rulesList) {
            if (rule.packageName !in installed) continue
            val oldPolicy = backup.rulesList.firstOrNull { it.policy.packageName == rule.packageName && it.policy.userId == rule.userId }?.policy
                ?: IsolationPolicy.newBuilder().setPackageName(rule.packageName).setUserId(rule.userId).build()
            val oldPrivate = LocalRules.root(oldPolicy)
            val newPolicy = oldPolicy.toBuilder().setUserId(userId).build()
            val oldPublic = "/storage/emulated/${rule.userId}"
            require(ManagerValidation.within(oldPrivate, rule.sourceDir) && ManagerValidation.within(oldPublic, rule.targetDir)) { "备份导出路径不属于所选应用和用户" }
            exports.addRules(rule.toBuilder().setUserId(userId).setSourceDir(LocalRules.root(newPolicy) + rule.sourceDir.removePrefix(oldPrivate))
                .setTargetDir(publicRoot + rule.targetDir.removePrefix(oldPublic)))
        }
        val monitorConfig = backup.monitorConfig.toBuilder().clearRoots()
        for (root in backup.monitorConfig.rootsList) {
            val appPolicy = backup.rulesList.map { it.policy }.firstOrNull { ManagerValidation.within(LocalRules.root(it), root) }
            val publicMatch = Regex("^/storage/emulated/[0-9]+(?=/|$)").find(root)
            val privateMatch = Regex("^/data/adb/storage-isolation/isolated/[0-9]+(?=/|$)").find(root)
            val mappedRoot = when {
                appPolicy != null -> LocalRules.root(appPolicy.toBuilder().setUserId(userId).build()) + root.removePrefix(LocalRules.root(appPolicy))
                publicMatch != null -> publicRoot + root.removePrefix(publicMatch.value)
                privateMatch != null -> "/data/adb/storage-isolation/isolated/$userId" + root.removePrefix(privateMatch.value)
                else -> throw IllegalArgumentException("备份监视目录不在支持范围内")
            }
            monitorConfig.addRoots(mappedRoot)
        }
        importSkipped = backup.rulesCount - mapped.size + backup.exportConfig.rulesCount - exports.rulesCount
        importPreview = backup.toBuilder().clearRules().addAllRules(mapped).setExportConfig(exports).setMonitorConfig(monitorConfig).build()
            .also(ManagerValidation::backup)
    }

    fun cancelImport() { importPreview = null }
    internal fun cancelUserRuleImport() { userRulePreview = null }
    internal fun restoreNeedsStop(sections: Set<RestoreSection>): Boolean =
        (exporter.metrics.running && (RestoreSection.ISOLATION in sections || RestoreSection.EXPORT in sections)) ||
            (monitor.metrics.running && (RestoreSection.ISOLATION in sections || RestoreSection.MONITOR in sections))

    internal fun restoreBackup(sections: Set<RestoreSection>) = task("已恢复所选配置") {
        check(connected) { "请先连接服务" }
        val backup = importPreview ?: return@task
        require(sections.isNotEmpty()) { "请选择要恢复的配置" }
        exporter = client.exportStatus()
        monitor = client.monitorStatus()
        check(!restoreNeedsStop(sections)) { "请先停止受影响的导出或监视服务" }
        rules = client.call(MsgType.MSG_MANAGER_RULES) { ManagerRules.parseFrom(it.payload) }
        var next = restoreLocalConfiguration(local, backup, sections, rules.rulesList, userId)
        val restoreServiceSettings = RestoreSection.STARTUP in sections || RestoreSection.SETTINGS in sections
        var serviceSettings = if (RestoreSection.STARTUP in sections) {
            require(backup.hasSettings()) { "所选备份未包含开机设置" }
            startupSettings(backup.settings, next, Process.myUid())
        } else null
        if (RestoreSection.SETTINGS in sections) {
            require(backup.hasSettings()) { "所选备份未包含界面设置" }
            serviceSettings = (serviceSettings ?: settings.toBuilder().setManagerUid(Process.myUid())
                .setExportConfig(next.exportConfig).setMonitorConfig(next.monitorConfig).build())
                .toBuilder()
                .setThemeMode(backup.settings.themeMode)
                .setDynamicColor(backup.settings.dynamicColor)
                .setAccentColor(backup.settings.accentColor)
                .setLanguageMode(backup.settings.languageMode)
                .setUiScale(backup.settings.uiScale)
                .setFuseFixerEnabled(backup.settings.fuseFixerEnabled)
                .setUpdateCheckOnLaunch(backup.settings.updateCheckOnLaunch)
                .setUpdateChannel(backup.settings.updateChannel)
                .setUpdateRepository(backup.settings.updateRepository)
                .setMonitorConfig(next.monitorConfig).build()
        }
        if (restoreServiceSettings) {
            ManagerValidation.backup(next.toBuilder().setSettings(serviceSettings!!.toBuilder()
                .setNotifyNewApps(next.settings.notifyNewApps)).build())
        }
        if (RestoreSection.ISOLATION in sections) {
            val updated = rules.rulesList.filterNot { it.uid / 100000 == userId } + backup.rulesList
            rules = client.call(MsgType.MSG_MANAGER_SAVE_RULES, ManagerSaveRules.newBuilder().setExpectedRaw(rules.raw)
                .addAllRules(updated).build()) { ManagerRules.parseFrom(it.payload) }
        }
        if (restoreServiceSettings) {
            settings = saveDaemonSettings(
                serviceSettings!!.toBuilder().setNotifyNewApps(next.settings.notifyNewApps).build(),
            )
            next = next.toBuilder().setSettings(settings.toBuilder().setNotifyNewApps(next.settings.notifyNewApps)).build()
        }
        persist(next)
        if (RestoreSection.NOTIFICATIONS in sections) NewAppAutomation.sync(context, next.newAppDefaults.enabled)
        importPreview = null
        if (RestoreSection.MONITOR in sections) {
            historyLive = true
            queryHistory(false)
        }
    }

    private data class LoadedApp(
        val info: ApplicationInfo,
        val name: String,
        val system: Boolean,
        val requestsStorage: Boolean,
        val sharedUserId: String = "",
    )
}
