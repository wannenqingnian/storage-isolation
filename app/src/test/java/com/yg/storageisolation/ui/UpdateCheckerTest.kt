package com.yg.storageisolation.ui

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.ManagerSettings

class UpdateCheckerTest {
    @Test fun `default repository is used when value is blank`() {
        assertEquals("wannenqingnian/storage-isolation", UpdateChecker.DEFAULT_REPOSITORY)
        assertEquals("wannenqingnian/storage-isolation", UpdateChecker.effectiveRepository(""))
        assertEquals("wannenqingnian/storage-isolation", UpdateChecker.effectiveRepository("   "))
        assertEquals("owner/repository", UpdateChecker.effectiveRepository(" owner/repository "))
    }

    @Test fun `repository normalization accepts common GitHub forms`() {
        assertEquals("owner/repository", UpdateChecker.normalizeRepository("owner/repository"))
        assertEquals("owner/repository", UpdateChecker.normalizeRepository(" owner/repository/ "))
        assertEquals("owner/repository",
            UpdateChecker.normalizeRepository("https://github.com/owner/repository/releases"))
        assertThrows(IllegalArgumentException::class.java) {
            UpdateChecker.normalizeRepository("https://example.com/owner/repository")
        }
    }

    @Test fun `version comparison handles v prefix prerelease and missing components`() {
        assertTrue(UpdateChecker.isNewer("v1.2.1", "1.2.0"))
        assertTrue(UpdateChecker.isNewer("1.3", "1.2.99"))
        assertFalse(UpdateChecker.isNewer("1.2.0", "1.2"))
        assertFalse(UpdateChecker.isNewer("1.2.0-beta", "1.2.0"))
    }

    @Test fun `asset selection prefers compact apk and zygisk zip`() {
        val assets = listOf(
            UpdateAsset("storage-isolation-1.3.0-debug.apk", "https://github.com/o/r/releases/download/v1.3.0/debug.apk", 5_000_000L),
            UpdateAsset("storage-isolation-1.3.0-compact.apk", "https://github.com/o/r/releases/download/v1.3.0/compact.apk", 4_400_000L),
            UpdateAsset("yg-storage-isolation-0.8.8.zip", "https://github.com/o/r/releases/download/v1.3.0/yg-storage-isolation-0.8.8.zip", 2_100_000L),
            UpdateAsset("notes.txt", "https://github.com/o/r/releases/download/v1.3.0/notes.txt", 1024L),
        )
        val (apk, zygisk) = UpdateChecker.selectAssets(assets)
        assertEquals("storage-isolation-1.3.0-compact.apk", apk?.name)
        assertEquals("yg-storage-isolation-0.8.8.zip", zygisk?.name)
    }

    @Test fun `backup validation rejects non normalized repository`() {
        val invalid = ManagerBackup.newBuilder().setFormatVersion(1)
            .setSettings(ManagerSettings.newBuilder()
                .setUpdateRepository("https://github.com/owner/repository/releases")).build()
        assertThrows(IllegalArgumentException::class.java) { ManagerValidation.backup(invalid) }
        ManagerValidation.backup(invalid.toBuilder().setSettings(
            ManagerSettings.newBuilder().setUpdateRepository("owner/repository")).build())
    }
}
