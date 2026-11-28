package com.yg.storageisolation.daemon

import org.junit.Assert.assertEquals
import org.junit.Test

class RootCommandTest {
    @Test fun kernelSuUsesGlobalMountNamespaceAndPreservesCommand() {
        val command = "printf '%s' 'a b; c'"
        assertEquals(listOf("su", "-M", "-c", command), rootCommand(command, null, null))
    }
    @Test fun magiskSuRetainsTargetZero() {
        assertEquals(listOf("/sbin/su", "-t", "0", "-c", "id"), rootCommand("id", "/sbin/su", "/sbin/magisk"))
    }
    @Test fun kernelSuUsesVisibleAbsoluteBinaryWhenPathIsIncomplete() {
        assertEquals(listOf("/system/bin/su", "-M", "-c", "id -u"), rootCommand("id -u", null, null, "/system/bin/su"))
    }
    @Test fun magiskBinaryRetainsSuApplet() {
        assertEquals(listOf("/sbin/magisk", "su", "-t", "0", "-c", "id"), rootCommand("id", null, "/sbin/magisk"))
    }
    @Test fun forceStopCommandRejectsUnsafePackageNames() {
        assertEquals("am force-stop --user 10 'com.example.app'", DaemonLauncher.forceStopCommand("com.example.app", 10))
        assertEquals(null, DaemonLauncher.forceStopCommand("com.example.app;reboot", 0))
        assertEquals(null, DaemonLauncher.forceStopCommand("com.example.app", -1))
    }
    @Test fun forceStopCommandsNeverStopTheManager() {
        assertEquals(
            listOf("am force-stop --user 0 'com.example.app'"),
            DaemonLauncher.forceStopCommands(
                listOf("com.yg.storageisolation", "com.example.app", "com.example.app"),
                0,
            ),
        )
    }
}
