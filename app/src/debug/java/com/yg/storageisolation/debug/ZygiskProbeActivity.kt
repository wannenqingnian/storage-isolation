package com.yg.storageisolation.debug

import android.app.Activity
import android.os.Bundle
import android.util.Log
import java.io.File

/** Debug-only probe; fixed test paths, no arbitrary file or command interface. */
class ZygiskProbeActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        runCatching {
            check(!File("/storage/emulated/0/yg_zygisk_probe.txt").exists())
            check(File("/storage/emulated/0/yg_isolated_probe.txt").readText().trim() == "isolated-only")
            File("/storage/emulated/0/yg_app_write_probe.txt").writeText("written-by-app")
            Log.i("YGZygiskProbe", "PASS: public hidden, private readable, app write succeeded")
        }.onFailure { Log.e("YGZygiskProbe", "FAIL", it) }
        finish()
    }
}
