package com.yg.storageisolation.ui

import java.nio.file.Files
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class AppLoggerTest {
    @Test fun `app logs rotate cleanly and preserve recent entries`() {
        val dir = Files.createTempDirectory("yg-log-test").toFile()
        try {
            val store = RotatingLogStore(dir, maxAppBytes = 256L, maxCrashBytes = 256L)
            repeat(15) { idx ->
                store.appendApp("I", "TestTag", "event-$idx padding-0123456789abcdef")
            }
            val text = store.readApp(maxBytes = 4096)
            assertTrue(text.contains("event-14"))
            assertTrue(text.contains("[I/TestTag]"))
            store.clearApp()
            assertTrue(store.readApp().isEmpty())
        } finally {
            dir.deleteRecursively()
        }
    }

    @Test fun `crash logs record stacktrace and support clearing`() {
        val dir = Files.createTempDirectory("yg-crash-test").toFile()
        try {
            val store = RotatingLogStore(dir, maxAppBytes = 256L, maxCrashBytes = 1024L)
            assertFalse(store.hasCrash())
            store.appendCrash("version=1.2.2 api=34", IllegalStateException("boom"))
            assertTrue(store.hasCrash())
            val text = store.readCrash()
            assertTrue(text.contains("=== CRASH"))
            assertTrue(text.contains("IllegalStateException"))
            assertTrue(text.contains("boom"))
            store.clearCrash()
            assertFalse(store.hasCrash())
        } finally {
            dir.deleteRecursively()
        }
    }
}
