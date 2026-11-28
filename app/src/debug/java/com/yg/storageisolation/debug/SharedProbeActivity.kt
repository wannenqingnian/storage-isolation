package com.yg.storageisolation.debug

import android.app.Activity
import android.os.Bundle
import android.util.Log
import java.io.File

class SharedProbeActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        runCatching {
            val view = File("/storage/emulated/0/PeerShared")
            when (intent.getStringExtra("mode")) {
                "writable" -> {
                    check(File(view, "owner-later.txt").readText() == "owner-created")
                    File(view, "consumer-rw-proof.txt").writeText("consumer-created")
                    check(File(view, "consumer-rw-proof.txt").readText() == "consumer-created")
                    Log.i("YGSharedProbe", "WRITABLE PASS")
                    return@runCatching
                }
                "revoked" -> {
                    check(runCatching { File(view, "owner-later.txt").readText() }.isFailure)
                    check(runCatching { File(view, "consumer-rw-proof.txt").readText() }.isFailure)
                    File("/storage/emulated/0/consumer-private.txt").writeText("private-write")
                    Log.i("YGSharedProbe", "REVOKED PASS")
                    return@runCatching
                }
            }
            val name = if (intent.getBooleanExtra("later", false)) "owner-later.txt" else "owner.txt"
            check(File(view, name).readText() == "owner-created")
            check(runCatching { File(view, "forbidden.txt").writeText("must-fail") }.isFailure)
            File("/storage/emulated/0/consumer-private.txt").writeText("private-write")
            Log.i("YGSharedProbe", "CONSUMER PASS: owner file readable, shared write refused, private write allowed")
        }.onFailure { Log.e("YGSharedProbe", "CONSUMER FAIL", it) }
        finish()
    }
}
