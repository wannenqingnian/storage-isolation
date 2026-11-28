// SPDX-License-Identifier: Apache-2.0
package com.yg.storageisolation.ui

import android.content.Context
import android.os.Build
import android.util.Log
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

internal class RotatingLogStore(
    private val directory: File,
    private val maxAppBytes: Long = 256L * 1024L,
    private val maxCrashBytes: Long = 128L * 1024L,
) {
    private val lock = Any()
    private val appFile get() = File(directory, "manager.log")
    private val appPrev get() = File(directory, "manager.log.1")
    private val crashFile get() = File(directory, "crash.log")
    private val crashPrev get() = File(directory, "crash.log.1")

    fun appendApp(level: String, tag: String, message: String, error: Throwable? = null) {
        append(appFile, appPrev, maxAppBytes, formatEntry(level, tag, message, error))
    }

    fun appendCrash(header: String, throwable: Throwable) {
        val trace = runCatching { Log.getStackTraceString(throwable) }.getOrNull().orEmpty()
            .ifEmpty { throwable.stackTraceToString() }
        val entry = buildString {
            append("=== CRASH ")
            append(timestamp())
            appendLine(" ===")
            if (header.isNotEmpty()) appendLine(header)
            appendLine(trace.trimEnd())
            appendLine()
        }
        append(crashFile, crashPrev, maxCrashBytes, entry)
    }

    fun readApp(maxBytes: Int = 64 * 1024): String = readTail(appPrev, appFile, maxBytes)

    fun readCrash(maxBytes: Int = 32 * 1024): String = readTail(crashPrev, crashFile, maxBytes)

    fun hasCrash(): Boolean = synchronized(lock) { crashFile.length() > 0L || crashPrev.length() > 0L }

    fun clearApp() = synchronized(lock) {
        appFile.delete()
        appPrev.delete()
    }

    fun clearCrash() = synchronized(lock) {
        crashFile.delete()
        crashPrev.delete()
    }

    private fun append(file: File, backup: File, limit: Long, text: String) {
        synchronized(lock) {
            runCatching {
                if (!directory.exists()) directory.mkdirs()
                val bytes = text.toByteArray(Charsets.UTF_8)
                if (file.exists() && file.length() + bytes.size > limit) {
                    if (backup.exists()) backup.delete()
                    file.renameTo(backup)
                }
                file.appendBytes(bytes)
            }
        }
    }

    private fun readTail(backup: File, current: File, maxBytes: Int): String = synchronized(lock) {
        val parts = listOf(backup, current)
            .filter { it.isFile && it.length() > 0L }
            .joinToString("") { runCatching { it.readText(Charsets.UTF_8) }.getOrDefault("") }
        if (parts.length <= maxBytes) return@synchronized parts
        "...[truncated earlier logs]...\n" + parts.takeLast(maxBytes)
    }

    private fun formatEntry(level: String, tag: String, message: String, error: Throwable?): String = buildString {
        append('[')
        append(timestamp())
        append("] [")
        append(level)
        append('/')
        append(tag)
        append("] ")
        append(message.replace('\r', ' ').trimEnd())
        if (error != null) {
            val detail = error.message?.takeIf { it.isNotBlank() } ?: error.javaClass.simpleName
            append(" (")
            append(error.javaClass.simpleName)
            append(": ")
            append(detail.replace('\r', ' ').replace('\n', ' '))
            append(')')
        }
        append('\n')
    }

    private fun timestamp(): String = synchronized(TIME_FORMAT) { TIME_FORMAT.format(Date()) }

    companion object {
        private val TIME_FORMAT = SimpleDateFormat("yyyy-MM-dd HH:mm:ss.SSS", Locale.US)
    }
}

object AppLogger {
    @Volatile
    private var store: RotatingLogStore? = null

    @Volatile
    private var crashInstalled = false

    fun init(context: Context) {
        if (store != null) return
        val dir = File(context.applicationContext.filesDir, "logs")
        store = RotatingLogStore(dir)
    }

    fun installCrashHandler(context: Context) {
        init(context)
        if (crashInstalled) return
        synchronized(this) {
            if (crashInstalled) return
            val app = context.applicationContext
            val previous = Thread.getDefaultUncaughtExceptionHandler()
            Thread.setDefaultUncaughtExceptionHandler { thread, throwable ->
                runCatching {
                    val pkgInfo = runCatching { app.packageManager.getPackageInfo(app.packageName, 0) }.getOrNull()
                    val header = "version=${pkgInfo?.versionName ?: "unknown"} api=${Build.VERSION.SDK_INT} abi=${Build.SUPPORTED_ABIS.joinToString(",")} thread=${thread.name}"
                    store?.appendCrash(header, throwable)
                    runCatching { Log.e("StorageIsolation", "Uncaught exception on ${thread.name}", throwable) }
                }
                previous?.uncaughtException(thread, throwable)
            }
            crashInstalled = true
        }
    }

    fun i(tag: String, message: String) {
        runCatching { Log.i(tag, message) }
        store?.appendApp("I", tag, message)
    }

    fun w(tag: String, message: String, error: Throwable? = null) {
        runCatching { if (error != null) Log.w(tag, message, error) else Log.w(tag, message) }
        store?.appendApp("W", tag, message, error)
    }

    fun e(tag: String, message: String, error: Throwable? = null) {
        runCatching { if (error != null) Log.e(tag, message, error) else Log.e(tag, message) }
        store?.appendApp("E", tag, message, error)
    }

    fun readAppLogs(maxBytes: Int = 48 * 1024): String = store?.readApp(maxBytes).orEmpty()

    fun readCrashLogs(maxBytes: Int = 24 * 1024): String = store?.readCrash(maxBytes).orEmpty()

    fun hasCrashLogs(): Boolean = store?.hasCrash() == true

    fun clearAppLogs() {
        store?.clearApp()
    }

    fun clearCrashLogs() {
        store?.clearCrash()
    }
}
