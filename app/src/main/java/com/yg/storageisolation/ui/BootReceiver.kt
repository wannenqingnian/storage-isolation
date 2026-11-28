package com.yg.storageisolation.ui

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.os.Process
import android.util.AtomicFile
import com.yg.storageisolation.daemon.DaemonLauncher
import java.io.File
import yg.storage_isolation.v1.ManagerBackup

internal fun shouldStartRootFallbackAtBoot(startAtBoot: Boolean): Boolean =
    startAtBoot

class BootReceiver : BroadcastReceiver() {
    override fun onReceive(context: Context, intent: Intent) {
        if (intent.action != Intent.ACTION_BOOT_COMPLETED) return
        val pending = goAsync()
        Thread({
            AppLogger.init(context)
            try {
                val config = AtomicFile(File(context.filesDir, "manager-settings.pb")).openRead().use {
                    ManagerBackup.parseFrom(it)
                }
                if (shouldStartRootFallbackAtBoot(config.settings.startAtBoot)) {
                    // KernelSU may expose su after the boot broadcast arrives.
                    for (attempt in 0 until 10) {
                        if (DaemonLauncher.rootBinaryAvailable()) break
                        Thread.sleep(1000)
                    }
                    AppLogger.i("BootReceiver", "attempting root daemon start at boot")
                    if (!DaemonLauncher.start(context, Process.myUid(), restore = true)) {
                        AppLogger.w("StorageIsolation", "root fallback daemon did not start at boot")
                    }
                }
            } catch (error: Exception) {
                AppLogger.w("StorageIsolation", "cannot start root fallback at boot", error)
            } finally {
                pending.finish()
            }
        }, "yg-root-boot").start()
    }
}
