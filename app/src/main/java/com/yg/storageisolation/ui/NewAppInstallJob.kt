package com.yg.storageisolation.ui

import android.app.job.JobInfo
import android.app.job.JobParameters
import android.app.job.JobScheduler
import android.app.job.JobService
import android.content.BroadcastReceiver
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ApplicationInfo
import android.os.Process
import android.util.AtomicFile
import androidx.core.content.ContextCompat
import com.yg.storageisolation.daemon.DaemonLauncher
import com.yg.storageisolation.ipc.DaemonClient
import com.yg.storageisolation.ipc.DaemonException
import java.io.File
import java.io.IOException
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.ManagerRules
import yg.storage_isolation.v1.ManagerSaveRules
import yg.storage_isolation.v1.MsgType

internal object NewAppAutomation {
    const val JOB_ID = 107
    const val CHECK_JOB_ID = 108
    const val EXTRA_PACKAGE = "new_app_package" // old notification links still open app details
    val configurationLock = Mutex()
    private val scanLock = Mutex()
    private var receiver: BroadcastReceiver? = null
    private fun prefs(context: Context) = context.getSharedPreferences("storage_isolation_settings", Context.MODE_PRIVATE)
    fun generation(context: Context) = prefs(context).getLong("auto_rules_generation", 0)
    fun status(context: Context) = prefs(context).getString("auto_rules_status", "").orEmpty()

    private suspend fun installed(context: Context): List<InstalledApp> = withContext(Dispatchers.IO) {
        context.packageManager.getInstalledPackages(0).mapNotNull { info ->
            val app = info.applicationInfo ?: return@mapNotNull null
            InstalledApp(info.packageName, app.uid, info.firstInstallTime,
                app.flags and (ApplicationInfo.FLAG_SYSTEM or ApplicationInfo.FLAG_UPDATED_SYSTEM_APP) != 0)
        }
    }

    suspend fun sync(context: Context, enabled: Boolean) {
        val app = context.applicationContext
        val scheduler = app.getSystemService(JobScheduler::class.java)
        if (!enabled) {
            scheduler.cancel(JOB_ID); scheduler.cancel(CHECK_JOB_ID)
            receiver?.let { app.unregisterReceiver(it) }; receiver = null
            prefs(app).edit().remove("auto_seen_apps").remove("install_check_ms").apply()
            return
        }
        if (!prefs(app).contains("auto_seen_apps")) {
            val baseline = installed(app).map { it.identity }.toSet()
            check(withContext(Dispatchers.IO) { prefs(app).edit().putStringSet("auto_seen_apps", baseline).commit() }) { "无法保存新应用基线" }
        }
        if (scheduler.getPendingJob(JOB_ID) == null) {
            check(scheduler.schedule(JobInfo.Builder(JOB_ID, ComponentName(app, NewAppInstallJob::class.java))
                .setPeriodic(JobInfo.getMinPeriodMillis()).setPersisted(true).build()) == JobScheduler.RESULT_SUCCESS) { "无法安排新应用自动检查" }
        }
        if (receiver == null) {
            val listener = object : BroadcastReceiver() {
                override fun onReceive(context: Context, intent: Intent) {
                    if (intent.action == Intent.ACTION_PACKAGE_ADDED && !intent.getBooleanExtra(Intent.EXTRA_REPLACING, false)) requestCheck(app)
                }
            }
            ContextCompat.registerReceiver(app, listener, IntentFilter(Intent.ACTION_PACKAGE_ADDED).apply { addDataScheme("package") }, ContextCompat.RECEIVER_NOT_EXPORTED)
            receiver = listener
        }
        requestCheck(app)
    }

    private fun requestCheck(context: Context) {
        context.getSystemService(JobScheduler::class.java).schedule(JobInfo.Builder(CHECK_JOB_ID,
            ComponentName(context, NewAppInstallJob::class.java)).setOverrideDeadline(0).build())
    }

    private suspend fun configuration(context: Context): ByteArray = configurationLock.withLock {
        withContext(Dispatchers.IO) { AtomicFile(File(context.filesDir, "manager-settings.pb")).openRead().use { it.readBytesBounded() } }
    }

    suspend fun checkInstalled(context: Context) = scanLock.withLock {
        val raw = configuration(context)
        val config = ManagerBackup.parseFrom(raw).also(ManagerValidation::backup)
        if (!config.newAppDefaults.enabled) return@withLock
        val preferences = prefs(context)
        val seen = preferences.getStringSet("auto_seen_apps", null)?.toSet() ?: return@withLock
        val apps = installed(context)
        val client = DaemonClient()
        var applied = 0
        for (app in apps.filterNot { it.identity in seen }) {
            if (!raw.contentEquals(configuration(context))) return@withLock
            if (newAppRule(app, context.packageName, Process.myUid() / 100000, config, emptyList()) == null) continue
            var saved = false
            for (attempt in 0..2) {
                val rules = try { client.call(MsgType.MSG_MANAGER_RULES) { ManagerRules.parseFrom(it.payload) } }
                catch (error: IOException) {
                    if (error is DaemonException) throw error
                    check(withContext(Dispatchers.IO) { DaemonLauncher.start(context, Process.myUid()) }) { "隔离服务暂不可用" }
                    delay(250)
                    client.call(MsgType.MSG_MANAGER_RULES) { ManagerRules.parseFrom(it.payload) }
                }
                val rule = newAppRule(app, context.packageName, Process.myUid() / 100000, config, rules.rulesList)
                if (rule == null) { saved = true; break }
                try {
                    ManagerValidation.requireRuleFormatSupport(rules, rules.rulesList + rule)
                    client.call(MsgType.MSG_MANAGER_SAVE_RULES, ManagerSaveRules.newBuilder().setExpectedRaw(rules.raw)
                        .addAllRules(rules.rulesList).addRules(rule).build()) { ManagerRules.parseFrom(it.payload) }
                    applied++; saved = true
                    preferences.edit().putLong("auto_rules_generation", generation(context) + 1)
                        .putString("auto_rules_status", "已自动配置 $applied 个新应用").apply()
                    AppLogger.i("YGNewAppDefaults", "Applied templates to " + app.packageName)
                    break
                } catch (error: DaemonException) {
                    if (!error.message.orEmpty().contains("rules changed")) throw error
                }
            }
            check(saved) { "规则正在被修改，稍后重试" }
        }
        if (!raw.contentEquals(configuration(context))) return@withLock
        check(withContext(Dispatchers.IO) {
            val edit = preferences.edit().putStringSet("auto_seen_apps", apps.map { it.identity }.toSet())
            if (applied == 0 && (status(context).isEmpty() || status(context).startsWith("服务暂不可用"))) edit.putString("auto_rules_status", "等待新应用安装")
            edit.commit()
        }) { "无法保存新应用检查进度" }
    }

    fun failed(context: Context, error: Exception) {
        AppLogger.init(context)
        AppLogger.w("YGNewAppDefaults", "Automatic configuration will retry", error)
        prefs(context).edit().putString("auto_rules_status", "服务暂不可用，后台将重试").apply()
    }
}

class NewAppInstallJob : JobService() {
    private val jobs = mutableMapOf<Int, Job>()
    override fun onStartJob(params: JobParameters): Boolean {
        jobs[params.jobId] = CoroutineScope(Dispatchers.Main).launch {
            var retry = false
            try { NewAppAutomation.checkInstalled(applicationContext) }
            catch (error: CancellationException) { throw error }
            catch (error: Exception) { NewAppAutomation.failed(applicationContext, error); retry = true }
            finally { if (coroutineContext[Job]?.isActive == true) { jobs.remove(params.jobId); jobFinished(params, retry) } }
        }
        return true
    }
    override fun onStopJob(params: JobParameters): Boolean { jobs.remove(params.jobId)?.cancel(); return true }
}
