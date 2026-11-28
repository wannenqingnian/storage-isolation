package com.yg.storageisolation.ui

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class RootFallbackTest {
    @Test fun `boot startup follows the setting independently of module files`() {
        assertTrue(shouldStartRootFallbackAtBoot(startAtBoot = true))
        assertFalse(shouldStartRootFallbackAtBoot(startAtBoot = false))
    }
}
