package com.yg.storageisolation.ui

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test
import yg.storage_isolation.v1.MonitorRecord

class MonitorSearchTest {
    @Test fun searchMatchesNamesAndAllPathsWithoutCaseSensitivity() {
        val record = MonitorRecord.newBuilder().setPackageName("com.example.camera")
            .setPath("content://media/1").setTargetPath("Pictures/相机")
            .setResolvedPath("/data/adb/isolated/DCIM/photo.jpg").build()
        for (query in listOf(" 相机 ", "CAMERA", "CONTENT://MEDIA", "dcim", "")) {
            assertTrue(query, monitorSearchMatches(record, query, "相机应用"))
        }
        assertFalse(monitorSearchMatches(record, "other.application", "相机应用"))
        assertFalse(monitorSearchMatches(MonitorRecord.getDefaultInstance(), "camera", ""))
    }
}
