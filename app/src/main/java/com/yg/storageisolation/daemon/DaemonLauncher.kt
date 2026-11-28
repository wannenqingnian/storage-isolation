package com.yg.storageisolation.daemon

import android.content.Context
import com.yg.storageisolation.ui.AppLogger
import java.io.File
import java.util.concurrent.TimeUnit

internal data class DiagnosticLogBundle(
    val appLogs: String = "",
    val crashLogs: String = "",
    val appLogcat: String = "",
    val environmentInfo: String = "",
    val storageAndProcesses: String = "",
    val daemonAndBootLogs: String = "",
    val exportLogs: String = "",
    val zygiskLogs: String = "",
    val systemCrashLogs: String = "",
    val rootError: String = "",
)

/**
 * Locates and starts the root daemon.
 *
 * The daemon is shipped inside the APK as `lib/<abi>/libdaemon.so`. The name
 * is only a packaging convention: the file is a normal ELF executable. With
 * `useLegacyPackaging = true` the installer extracts it to
 * `ApplicationInfo.nativeLibraryDir`, which is the only location where an
 * executable can actually be run from.
 *
 * The daemon must run as root, so it is started through `su`.
 */
object DaemonLauncher {

    private const val TAG = "StorageIsolation"

    /** File name of the packaged daemon inside the APK. */
    const val DAEMON_LIB_NAME = "libdaemon.so"

    /**
     * Returns the packaged daemon path, or null when this APK does not carry
     * a binary for the current ABI.
     *
     * The file is already extracted by the package manager, so no copy is
     * needed. It only has to be made executable, because the installer
     * extracts native libraries without the execute bit.
     */
    fun locateDaemon(context: Context): File? {
        val nativeDir = context.applicationInfo.nativeLibraryDir ?: return null
        val candidate = File(nativeDir, DAEMON_LIB_NAME)
        if (!candidate.exists()) {
            AppLogger.w(TAG, "daemon binary missing at ${candidate.absolutePath}")
            return null
        }
        if (!candidate.canExecute() && !candidate.setExecutable(true, false)) {
            AppLogger.w(TAG, "cannot mark ${candidate.absolutePath} executable")
        }
        return candidate
    }

    /**
     * Builds the root shell command that starts the daemon.
     *
     * `nohup` plus a background job detaches the daemon from the shell so it
     * survives the shell exiting. `--manager-uid` tells the daemon which uid
     * is allowed to connect to its abstract socket.
     */
    fun buildStartCommand(daemonPath: String, managerUid: Int, restore: Boolean = false): String = buildString {
        append("umask 077; ")
        append("if [ ! -L /data/adb/storage-isolation ] && mkdir -p /data/adb/storage-isolation 2>/dev/null; then ")
        append("if [ -f /data/adb/storage-isolation/daemon.log ] && [ \"\$(wc -c < /data/adb/storage-isolation/daemon.log)\" -gt 262144 ]; then ")
        append("mv /data/adb/storage-isolation/daemon.log /data/adb/storage-isolation/daemon.log.1 2>/dev/null; fi; ")
        append("LOG=/data/adb/storage-isolation/daemon.log; else LOG=/dev/null; fi; ")
        append("nohup ")
        append(shellQuote(daemonPath))
        append(" --manager-uid ")
        append(managerUid)
        append(" --worker-path ")
        append(shellQuote(File(File(daemonPath).parentFile, "libmountworker.so").absolutePath))
        if (restore) append(" --restore")
        append(" </dev/null >>\"\$LOG\" 2>&1 &")
    }

    /**
     * Starts the daemon through the root shell.
     *
     * @return true when the root shell accepted the command. This does not
     *   prove that the daemon is serving: callers should follow up with a
     *   handshake over [com.yg.storageisolation.ipc.DaemonClient].
     */
    fun start(context: Context, managerUid: Int, restore: Boolean = false): Boolean {
        AppLogger.init(context)
        val daemon = locateDaemon(context) ?: return false
        val command = buildStartCommand(daemon.absolutePath, managerUid, restore)
        AppLogger.i(TAG, "starting daemon (restore=$restore, uid=$managerUid)")

        return try {
            val process = rootProcess(command)
            if (!process.waitFor(20, TimeUnit.SECONDS)) {
                process.destroyForcibly()
                AppLogger.e(TAG, "timeout starting daemon via su")
                return false
            }
            val exitCode = process.exitValue()
            val output = runCatching { process.inputStream.bufferedReader().readText().trim() }.getOrDefault("")
            if (exitCode != 0) {
                AppLogger.e(TAG, "su exited with $exitCode while starting the daemon${if (output.isNotEmpty()) ": $output" else ""}")
                false
            } else {
                AppLogger.i(TAG, "daemon launch command accepted")
                true
            }
        } catch (e: Exception) {
            AppLogger.e(TAG, "failed to start daemon", e)
            false
        }
    }

    /**
     * Stops a running daemon.
     *
     * The daemon exits on SIGTERM, which closes the socket immediately.
     */
    fun stop(): Boolean {
        return try {
            // Android replaces uninstalled library paths with UUIDs in /proc/pid/exe.
            // Check argv[0] only; matching entire shell commands can terminate su itself.
            val command = "stopped=0; for pid in \$(pidof libdaemon.so daemon); do " +
                "case \"\$(tr '\\000' '\\n' < /proc/\$pid/cmdline | head -n 1)\" in " +
                "/data/app/*/com.yg.storageisolation*/lib/*/libdaemon.so|/data/adb/modules*/yg_storage_isolation/bin/daemon) " +
                "kill -TERM \"\$pid\" || exit 1; stopped=1;; " +
                "esac; done; " +
                "if [ \"\$stopped\" = 1 ]; then " +
                "for i in 1 2 3 4 5 6 7 8 9 10; do " +
                "alive=0; for pid in \$(pidof libdaemon.so daemon); do " +
                "case \"\$(tr '\\000' '\\n' < /proc/\$pid/cmdline | head -n 1)\" in " +
                "/data/app/*/com.yg.storageisolation*/lib/*/libdaemon.so|/data/adb/modules*/yg_storage_isolation/bin/daemon) alive=1;; " +
                "esac; done; [ \"\$alive\" = 0 ] && break; sleep 0.1; done; fi"
            val process = rootProcess(command)
            if (!process.waitFor(10, TimeUnit.SECONDS)) {
                process.destroyForcibly()
                AppLogger.e(TAG, "timeout stopping daemon via su")
                return false
            }
            val ok = process.exitValue() == 0
            AppLogger.i(TAG, "stop daemon command exit=${process.exitValue()}")
            ok
        } catch (e: Exception) {
            AppLogger.e(TAG, "failed to stop daemon", e)
            false
        }
    }

    /**
     * True when the device grants root access to this app.
     *
     * Runs `id` through `su` and checks for the root uid in the output.
     */
    fun hasRootAccess(): Boolean {
        return try {
            val process = rootProcess("id -u")
            if (!process.waitFor(20, TimeUnit.SECONDS)) { process.destroyForcibly(); return false }
            val output = process.inputStream.bufferedReader().readText().trim()
            process.waitFor()
            output == "0"
        } catch (e: Exception) {
            false
        }
    }

    fun moduleActive(): Boolean {
        return try {
            val process = rootProcess(
                "test -f /data/adb/modules/yg_storage_isolation/module.prop && " +
                    "test ! -e /data/adb/modules/yg_storage_isolation/disable && " +
                    "test ! -e /data/adb/modules/yg_storage_isolation/remove"
            )
            if (!process.waitFor(10, TimeUnit.SECONDS)) {
                process.destroyForcibly()
                return false
            }
            process.exitValue() == 0
        } catch (e: Exception) {
            AppLogger.w(TAG, "cannot inspect the companion module", e)
            false
        }
    }

    internal fun forceStopCommand(packageName: String, userId: Int): String? {
        if (userId !in 0..21474 ||
            !packageName.matches(Regex("[A-Za-z_][A-Za-z0-9_]*(\\.[A-Za-z_][A-Za-z0-9_]*)+"))) return null
        return "am force-stop --user $userId '$packageName'"
    }

    internal fun forceStopPackages(packageNames: Collection<String>, userId: Int): Boolean {
        val commands = forceStopCommands(packageNames, userId)
        if (commands.isEmpty()) return false
        return try {
            val process = rootProcess(commands.joinToString("; "))
            if (!process.waitFor(10, TimeUnit.SECONDS)) {
                process.destroyForcibly()
                return false
            }
            process.exitValue() == 0
        } catch (error: Exception) {
            AppLogger.w(TAG, "failed to stop packages $packageNames", error)
            false
        }
    }

    internal fun forceStopCommands(packageNames: Collection<String>, userId: Int): List<String> =
        packageNames.asSequence()
            .filterNot { it == "com.yg.storageisolation" }
            .distinct()
            .mapNotNull { forceStopCommand(it, userId) }
            .toList()

    internal fun installedAppUids(userIds: Set<Int>, systemOnly: Boolean = false): Map<Int, Map<String, Int>> {
        require(userIds.size <= 32 && userIds.all { it in 0..21474 }) { "Android 用户范围无效" }
        if (userIds.isEmpty()) return emptyMap()
        val command = userIds.sorted().joinToString("; ") { id ->
            "echo yg-user:$id; /system/bin/cmd package list packages --user $id -U ${if (systemOnly) "-s" else ""} || echo yg-unavailable"
        }
        val process = rootProcess(command)
        val reader = java.util.concurrent.FutureTask {
            val maps = linkedMapOf<Int, MutableMap<String, Int>>()
            var user: Int? = null
            val entry = Regex("^package:([^ ]+) uid:([0-9]+)$")
            process.inputStream.bufferedReader().useLines { lines ->
                for (line in lines) {
                    if (line.startsWith("yg-user:")) {
                        user = line.substringAfter(':').toIntOrNull()?.takeIf { it in userIds }
                        user?.let { maps[it] = mutableMapOf() }
                    } else if (line == "yg-unavailable") {
                        user?.let { maps.remove(it) }
                    } else {
                        val match = entry.matchEntire(line) ?: continue
                        val uid = match.groupValues[2].toIntOrNull() ?: continue
                        if (user != null && uid / 100000 == user && uid % 100000 in 10000..19999) {
                            maps[user]?.set(match.groupValues[1], uid)
                        }
                    }
                }
            }
            maps
        }
        Thread(reader, "yg-package-list").apply { isDaemon = true }.start()
        try {
            check(process.waitFor(20, TimeUnit.SECONDS) && process.exitValue() == 0) { "无法读取 Android 用户的应用列表" }
            return reader.get(2, TimeUnit.SECONDS)
        } finally {
            process.destroyForcibly()
        }
    }

    internal fun androidUserIds(): List<Int> {
        val process = rootProcess("/system/bin/pm list users")
        try {
            check(process.waitFor(10, TimeUnit.SECONDS) && process.exitValue() == 0) { "无法读取 Android 用户" }
            return parseAndroidUserIds(process.inputStream.bufferedReader().readText()).also {
                check(it.isNotEmpty()) { "未找到 Android 用户" }
            }
        } finally { process.destroyForcibly() }
    }

    internal fun magiskDenyList(packageName: String): MagiskDenyList? {
        val command = "magisk --denylist status; magisk --denylist ls"
        val process = rootProcess(command)
        val reader = java.util.concurrent.FutureTask {
            process.inputStream.use { input ->
                val buffer = ByteArray(256 * 1024 + 1)
                var size = 0
                while (size < buffer.size) {
                    val count = input.read(buffer, size, buffer.size - size)
                    if (count < 0) break
                    size += count
                }
                buffer.copyOf(size)
            }
        }
        Thread(reader, "yg-magisk-status").apply { isDaemon = true }.start()
        return try {
            if (!process.waitFor(8, TimeUnit.SECONDS) || process.exitValue() != 0) return null
            val bytes = reader.get(2, TimeUnit.SECONDS)
            if (bytes.size > 256 * 1024) return null
            MagiskDenyList.parse(bytes.toString(Charsets.UTF_8), packageName)
        } finally {
            process.destroyForcibly()
        }
    }

    internal fun diagnosticLogs(includeModule: Boolean = true): String {
        val appLogcat = runCatching { readAppLogcat() }.getOrElse { "[app logcat]\n读取失败: ${it.message}\n" }
        if (!includeModule) return appLogcat
        val rootLogs = runCatching { readRootDiagnosticLogs() }
            .getOrElse { "[root diagnostic error]\n${it.message ?: "无法取得 root 权限或读取失败"}\n" }
        val combined = appLogcat + "\n" + rootLogs
        val maxBytes = 256 * 1024
        return if (combined.length <= maxBytes) combined
        else combined.take(maxBytes) + "\n[日志过长，已截断]"
    }

    internal fun collectLogBundle(includeRootLogs: Boolean = true): DiagnosticLogBundle {
        val appLogs = AppLogger.readAppLogs()
        val crashLogs = AppLogger.readCrashLogs()
        val appLogcat = runCatching { readAppLogcat() }.getOrElse { "读取失败: ${it.message}" }
        if (!includeRootLogs) {
            return DiagnosticLogBundle(
                appLogs = appLogs,
                crashLogs = crashLogs,
                appLogcat = appLogcat,
            )
        }
        return runCatching {
            val raw = readRootDiagnosticLogs()
            val sections = splitLogSections(raw)
            DiagnosticLogBundle(
                appLogs = appLogs,
                crashLogs = crashLogs,
                appLogcat = appLogcat,
                environmentInfo = sections["device env"].orEmpty(),
                storageAndProcesses = sections["storage mounts"].orEmpty(),
                daemonAndBootLogs = listOfNotNull(
                    sections["module boot"]?.takeIf { it.isNotBlank() }?.let { "[module boot]\n$it" },
                    sections["daemon log"]?.takeIf { it.isNotBlank() }?.let { "[daemon log]\n$it" },
                ).joinToString("\n\n"),
                exportLogs = sections["export log"].orEmpty(),
                zygiskLogs = sections["zygisk"].orEmpty(),
                systemCrashLogs = listOfNotNull(
                    sections["system crash"]?.takeIf { it.isNotBlank() }?.let { "[system crash]\n$it" },
                    sections["native tombstones"]?.takeIf { it.isNotBlank() }?.let { "[native tombstones]\n$it" },
                ).joinToString("\n\n"),
            )
        }.getOrElse { error ->
            DiagnosticLogBundle(
                appLogs = appLogs,
                crashLogs = crashLogs,
                appLogcat = appLogcat,
                rootError = error.message ?: "无法读取服务与模块日志",
            )
        }
    }

    private fun readAppLogcat(): String {
        val process = ProcessBuilder("/system/bin/logcat", "-d", "-v", "threadtime", "-t", "150", "--pid=${android.os.Process.myPid()}")
            .redirectErrorStream(true).start()
        return "[app logcat]\n" + readProcessBounded(process, 32 * 1024)
    }

    private fun readRootDiagnosticLogs(): String {
        val script = buildString {
            append("printf '[device env]\\n'; ")
            append("printf 'kernel: '; uname -a 2>/dev/null; ")
            append("printf 'selinux: '; getenforce 2>/dev/null || echo unknown; ")
            append("if [ -x /data/adb/ksu/bin/ksud ]; then printf 'ksu: '; /data/adb/ksu/bin/ksud -V 2>/dev/null; fi; ")
            append("if command -v magisk >/dev/null 2>&1; then printf 'magisk: '; magisk -v 2>/dev/null; fi; ")
            append("if [ -x /data/adb/apd ]; then printf 'apatch: '; /data/adb/apd -V 2>/dev/null; fi; ")
            append("printf 'modules:\\n'; ")
            append("for m in /data/adb/modules/*; do [ -d \"\$m\" ] || continue; ")
            append("name=\$(basename \"\$m\"); ver=\$(grep '^version=' \"\$m/module.prop\" 2>/dev/null | head -n 1 | cut -d= -f2- | tr -d '\\r'); ")
            append("st=enabled; [ -f \"\$m/disable\" ] && st=disabled; [ -f \"\$m/remove\" ] && st=removing; ")
            append("printf '  %s (%s) [%s]\\n' \"\$name\" \"\${ver:-?}\" \"\$st\"; done; ")
            append("printf '\\n[storage mounts]\\n'; ")
            append("grep -E '(/storage/emulated|/mnt/pass_through|/mnt/user|/data/media|fuse|sdcardfs)' /proc/1/mountinfo 2>/dev/null | head -n 50 | tail -c 16384; ")
            append("printf 'processes:\\n'; ps -ef 2>/dev/null | grep -E '(daemon|mountworker|mediaprovider|zygisk)' | grep -v grep | head -n 24; ")
            append("printf 'data_root:\\n'; ls -la /data/adb/storage-isolation 2>/dev/null | head -n 40; ")
            append("tx_cnt=\$(ls -1 /data/adb/storage-isolation/transactions 2>/dev/null | wc -l); printf 'pending_tx=%s\\n' \"\$tx_cnt\"; ")
            append("printf '\\n[module boot]\\n'; tail -c 20480 /data/adb/storage-isolation/boot.log 2>/dev/null; ")
            append("printf '\\n[daemon log]\\n'; ")
            append("if [ -f /data/adb/storage-isolation/daemon.log.1 ]; then printf -- '--- previous daemon.log.1 ---\\n'; tail -c 8192 /data/adb/storage-isolation/daemon.log.1 2>/dev/null; printf -- '\\n--- current daemon.log ---\\n'; fi; ")
            append("tail -c 32768 /data/adb/storage-isolation/daemon.log 2>/dev/null; ")
            append("printf '\\n[export log]\\n'; tail -c 16384 /data/adb/storage-isolation/export.log 2>/dev/null; ")
            append("printf '\\n[zygisk]\\n'; /system/bin/logcat -d -v threadtime -s YGZygisk YGFuse YGProvider YGMonitor YGShared 2>/dev/null | tail -n 180 | tail -c 32768; ")
            append("printf '\\n[system crash]\\n'; /system/bin/logcat -b main,crash -d -v threadtime -s AndroidRuntime:E DEBUG:F libc:F 2>/dev/null | tail -n 80 | tail -c 20480; ")
            append("printf '\\n[native tombstones]\\n'; ")
            append("for t in \$(ls -1t /data/tombstones/tombstone_* 2>/dev/null | grep -v '\\.pb\$' | head -n 3); do ")
            append("printf -- '--- %s ---\\n' \"\$(basename \"\$t\")\"; ")
            append("head -n 80 \"\$t\" 2>/dev/null | grep -E '^(Timestamp:|Build fingerprint:|ABI:|pid:|signal |Abort message:|Cause:|    #0[0-9]|    #1[0-4])' | head -n 28; ")
            append("done | tail -c 20480")
        }
        val process = rootProcess(script)
        return readProcessBounded(process, 224 * 1024)
    }

    private fun readProcessBounded(process: Process, maxBytes: Int): String {
        val reader = java.util.concurrent.FutureTask {
            val saved = java.io.ByteArrayOutputStream()
            var truncated = false
            process.inputStream.use { input ->
                val buffer = ByteArray(4096)
                while (true) {
                    val count = input.read(buffer)
                    if (count < 0) break
                    val keep = minOf(count, maxBytes - saved.size())
                    if (keep > 0) saved.write(buffer, 0, keep)
                    if (keep < count) truncated = true
                }
            }
            saved.toString("UTF-8").replace("\u0000", "") + if (truncated) "\n[日志过长，已截断]" else ""
        }
        Thread(reader, "yg-diagnostic-logs").apply { isDaemon = true }.start()
        return try {
            check(process.waitFor(12, TimeUnit.SECONDS)) { "日志读取超时" }
            check(process.exitValue() == 0) { "无法读取日志" }
            reader.get(2, TimeUnit.SECONDS)
        } finally {
            process.destroyForcibly()
        }
    }

    internal fun splitLogSections(raw: String): Map<String, String> {
        val result = linkedMapOf<String, StringBuilder>()
        var current = ""
        for (line in raw.lineSequence()) {
            val trimmed = line.trim()
            if (trimmed.startsWith("[") && trimmed.endsWith("]") && trimmed.length in 3..32) {
                current = trimmed.substring(1, trimmed.length - 1)
                result.getOrPut(current) { StringBuilder() }
            } else if (current.isNotEmpty()) {
                result.getValue(current).appendLine(line)
            }
        }
        return result.mapValues { it.value.toString().trimEnd() }
    }

    private fun shellQuote(value: String): String {
        // The path comes from the package manager and cannot contain a single
        // quote, but quoting keeps the command safe if that ever changes.
        return "'" + value.replace("'", "'\\''") + "'"
    }

    internal fun rootBinaryAvailable(): Boolean = rootArguments("id -u").first() != "su"

    private fun rootArguments(command: String): List<String> {
        val magisk = listOf("/debug_ramdisk/su", "/sbin/su").firstOrNull { File(it).canExecute() }
        val binary = listOf("/debug_ramdisk/magisk", "/sbin/magisk").firstOrNull { File(it).canExecute() }
        val candidates = listOf("/system/bin/su", "/system/xbin/su", "/vendor/bin/su") +
            System.getenv("PATH").orEmpty().split(File.pathSeparator).filter(String::isNotBlank).map { "$it/su" }
        val systemSu = candidates.firstOrNull { File(it).canExecute() }
        return rootCommand(command, magisk, binary, systemSu)
    }

    private fun rootProcess(command: String): Process {
        val args = rootArguments(command)
        android.util.Log.d(TAG, "requesting root via ${args.first()}")
        return ProcessBuilder(args).redirectErrorStream(true).start()
    }
}
