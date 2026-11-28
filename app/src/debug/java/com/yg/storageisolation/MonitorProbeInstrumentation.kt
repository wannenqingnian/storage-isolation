package com.yg.storageisolation

import android.app.Instrumentation
import android.os.Bundle
import java.io.File
import java.io.FileInputStream
import android.app.Activity
import android.os.Process
import android.util.Log

/** Runs in the real app process after Zygisk specialization, only in debug builds. */
class MonitorProbeInstrumentation : Instrumentation() {
    override fun onCreate(arguments: Bundle?) { super.onCreate(arguments); start() }
    override fun onStart() {
        val result = Bundle()
        try {
            val root = File("/storage/emulated/0/yg-monitor-probe")
            check(root.exists() || root.mkdir())
            val source = File(root, "success.txt")
            source.writeText("written by actual app")
            check(source.readText() == "written by actual app")
            val missing = File(root, "missing.txt")
            check(!missing.exists())
            try { FileInputStream(missing).close(); error("missing file unexpectedly opened") }
            catch (_: java.io.FileNotFoundException) { }
            val renamed = File(root, "renamed.txt")
            check(source.renameTo(renamed))
            check(renamed.delete())
            // Leave the process alive long enough for the bounded collector to drain.
            Thread.sleep(2500)
            result.putString("stream", "PASS: actual app create/read/failure/rename/delete")
            finish(-1, result)
        } catch (error: Exception) {
            result.putString("stream", "FAIL: ${error.message}")
            finish(0, result)
        }
    }
}

class MonitorPausedProbeActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        runCatching {
            val queue = File(cacheDir, "yg-monitor-${Process.myPid()}.bin")
            check(queue.exists() && !queue.canWrite()) { "capture queue is not paused" }
            val before = queue.length()
            File("/storage/emulated/0/yg-monitor-paused-probe.txt").writeText("actual app after stop")
            check(queue.length() == before) { "paused queue received new records" }
            Log.i("YGMonitorPause", "PASS: existing process writes file without recording after stop")
        }.onFailure { Log.e("YGMonitorPause", "FAIL", it) }
        finish()
    }
}
