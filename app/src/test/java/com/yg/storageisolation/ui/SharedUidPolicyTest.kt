package com.yg.storageisolation.ui

import org.junit.Assert.assertEquals
import org.junit.Test

class SharedUidPolicyTest {
    @Test fun sharedUidGroupIncludesOnlyInstalledPackagesWithTheSameUid() {
        val app = ManagedApp("Main", "com.example.main", 10123, false, null)
        val sameUid = app.copy(name = "Companion", packageName = "com.example.companion")
        val otherUid = app.copy(name = "Other", packageName = "com.example.other", uid = 10124)
        assertEquals(listOf(sameUid, app), sharedUidMembers(listOf(otherUid, sameUid, app), app))
        assertEquals(listOf(app), sharedUidMembers(listOf(otherUid, app), app))
        assertEquals(listOf(app), sharedUidMembers(emptyList(), app))
    }
}
