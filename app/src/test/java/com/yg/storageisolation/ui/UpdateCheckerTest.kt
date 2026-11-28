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

    @Test fun `backup validation rejects non normalized repository`() {
        val invalid = ManagerBackup.newBuilder().setFormatVersion(1)
            .setSettings(ManagerSettings.newBuilder()
                .setUpdateRepository("https://github.com/owner/repository/releases")).build()
        assertThrows(IllegalArgumentException::class.java) { ManagerValidation.backup(invalid) }
        ManagerValidation.backup(invalid.toBuilder().setSettings(
            ManagerSettings.newBuilder().setUpdateRepository("owner/repository")).build())
    }
}
