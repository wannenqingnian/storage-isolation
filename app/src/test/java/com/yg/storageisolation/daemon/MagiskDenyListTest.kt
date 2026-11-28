package com.yg.storageisolation.daemon

import org.junit.Assert.*
import org.junit.Test

class MagiskDenyListTest {
    @Test fun `display only processes for the exact package and keep enforcement separate`() {
        val output = "Denylist is not enforced\ncom.example.app2|com.example.app2\ncom.example.app|com.example.app:worker\n"
        assertEquals(MagiskDenyList(false, listOf("com.example.app:worker")), MagiskDenyList.parse(output, "com.example.app"))
        assertEquals(MagiskDenyList(true, emptyList()), MagiskDenyList.parse("Denylist is enforced\n", "com.example.app"))
    }

    @Test fun `failed or unexpected output is not an empty list`() {
        assertNull(MagiskDenyList.parse("permission denied", "com.example.app"))
        assertNull(MagiskDenyList.parse("Denylist is enforced\ncommand not supported", "com.example.app"))
    }
}
