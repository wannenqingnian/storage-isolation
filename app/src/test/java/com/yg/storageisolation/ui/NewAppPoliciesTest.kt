package com.yg.storageisolation.ui

import org.junit.Assert.*
import org.junit.Test
import yg.storage_isolation.v1.FolderTemplate
import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.ManagerRule
import yg.storage_isolation.v1.NewAppDefaults

class NewAppPoliciesTest {
    private val template = FolderTemplate.newBuilder().setId("photos").setTitle("照片").addWhitelistDirs("Pictures").build()
    private val config = ManagerBackup.newBuilder().setFormatVersion(1).addFolderTemplates(template)
        .setNewAppDefaults(NewAppDefaults.newBuilder().setEnabled(true).addTemplateIds("photos")).build()
    private val app = InstalledApp("com.example.newapp", 10123, 1000, false)

    @Test fun createsEnabledRuleWithTemplateReferenceAndExpandedDirectories() {
        val rule = newAppRule(app, "com.yg.storageisolation", 0, config, emptyList())!!
        assertEquals(10123, rule.uid)
        assertFalse(rule.disabled)
        assertEquals(listOf("photos"), rule.policy.templateIdsList)
        assertEquals(listOf("Pictures"), rule.policy.whitelistDirsList)
        assertEquals(0, rule.policy.directWhitelistDirsCount)
        assertTrue(rule.policy.provider.restrictMedia)
        assertTrue(rule.policy.provider.restrictDownloads)
        assertTrue(defaultProviderPolicy().restrictMedia && defaultProviderPolicy().restrictDownloads)
    }

    @Test fun preservesManualRulesIncludingExplicitlyDisabledRules() {
        for (disabled in listOf(false, true)) {
            val existing = ManagerRule.newBuilder().setUid(app.uid).setDisabled(disabled)
                .setPolicy(IsolationPolicy.newBuilder().setPackageName(app.packageName).setUserId(0).addWhitelistDirs("Download")).build()
            assertNull(newAppRule(app, "com.yg.storageisolation", 0, config, listOf(existing)))
        }
    }

    @Test fun excludesSystemManagerOtherUsersAndUnsupportedUids() {
        for (candidate in listOf(app.copy(system = true), app.copy(packageName = "com.yg.storageisolation"),
            app.copy(uid = 110123), app.copy(uid = 1000), app.copy(uid = 99001))) {
            assertNull(newAppRule(candidate, "com.yg.storageisolation", 0, config, emptyList()))
        }
        assertNull(newAppRule(app, "com.yg.storageisolation", 0,
            config.toBuilder().setNewAppDefaults(config.newAppDefaults.toBuilder().setEnabled(false)).build(), emptyList()))
    }

    @Test fun rejectsMissingEmptyDuplicateAndUnusableSelections() {
        for (defaults in listOf(NewAppDefaults.newBuilder().setEnabled(true).build(),
            NewAppDefaults.newBuilder().setEnabled(true).addTemplateIds("missing").build(),
            NewAppDefaults.newBuilder().setEnabled(true).addTemplateIds("photos").addTemplateIds("photos").build())) {
            assertThrows(IllegalArgumentException::class.java) { ManagerValidation.backup(config.toBuilder().setNewAppDefaults(defaults).build()) }
        }
        val first = template.toBuilder().clearWhitelistDirs().addAllWhitelistDirs((1..70).map { "First$it" }).build()
        val second = first.toBuilder().setId("second").clearWhitelistDirs().addAllWhitelistDirs((1..70).map { "Second$it" }).build()
        val combined = config.toBuilder().setFolderTemplates(0, first).addFolderTemplates(second)
            .setNewAppDefaults(config.newAppDefaults.toBuilder().addTemplateIds("second")).build()
        assertThrows(IllegalArgumentException::class.java) { ManagerValidation.backup(combined) }
    }

    @Test fun backupRoundTripAndSelectiveRestoreKeepDefaults() {
        val parsed = ManagerBackup.parseFrom(config.toByteArray())
        assertEquals(config.newAppDefaults, parsed.newAppDefaults)
        val current = config.toBuilder().clearNewAppDefaults().build()
        val restored = restoreLocalConfiguration(current, parsed, setOf(RestoreSection.NOTIFICATIONS), emptyList(), 0)
        assertEquals(config.newAppDefaults, restored.newAppDefaults)
        assertEquals(current.folderTemplatesList, restored.folderTemplatesList)
        val legacy = parsed.toBuilder().clearNewAppDefaults().build()
        assertFalse(restoreLocalConfiguration(config, legacy, setOf(RestoreSection.NOTIFICATIONS), emptyList(), 0).newAppDefaults.enabled)
    }

}
