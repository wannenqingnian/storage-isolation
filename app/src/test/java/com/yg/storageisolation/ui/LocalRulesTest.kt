package com.yg.storageisolation.ui

import org.junit.Assert.*
import org.junit.Test
import yg.storage_isolation.v1.FolderTemplate
import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.LocalAppRule
import yg.storage_isolation.v1.LocalExportRule
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.SharedFolder
import yg.storage_isolation.v1.StorageLocation

class LocalRulesTest {
    private val photos = FolderTemplate.newBuilder().setId("photos").setTitle("照片").addWhitelistDirs("Pictures").build()
    private fun base() = IsolationPolicy.newBuilder().setPackageName("com.example.app").build()
    @Test fun `template expansion preserves direct directories and removes duplicates`() {
        val policy = base().toBuilder().addDirectWhitelistDirs("Download").addTemplateIds("photos").build()
        val expanded = LocalRules.expand(policy, listOf(photos))
        assertEquals(listOf("Download", "Pictures"), expanded.whitelistDirsList)
        val repeated = photos.toBuilder().addWhitelistDirs("Download").build()
        assertEquals(listOf("Download", "Pictures"), LocalRules.expand(policy, listOf(repeated)).whitelistDirsList)
    }
    @Test fun `removing a template removes only its derived directories`() {
        val policy = LocalRules.expand(base().toBuilder().addDirectWhitelistDirs("Download").addTemplateIds("photos").build(), listOf(photos))
        assertEquals(listOf("Download"), LocalRules.withTemplates(policy, emptyList(), emptyList()).whitelistDirsList)
    }
    @Test fun `unknown template cannot silently drop visibility rules`() {
        assertTrue(runCatching { LocalRules.expand(base().toBuilder().addTemplateIds("missing").build(), emptyList()) }.isFailure)
    }
    @Test fun `reconnect synchronizes known templates while unknown snapshots need explicit removal`() {
        val initial = LocalRules.expand(base().toBuilder().addDirectWhitelistDirs("Download").addTemplateIds("photos").build(), listOf(photos))
        val updated = photos.toBuilder().clearWhitelistDirs().addWhitelistDirs("DCIM").build()
        assertEquals(listOf("Download", "DCIM"), LocalRules.refreshTemplates(initial, listOf(updated)).whitelistDirsList)
        assertEquals(initial, LocalRules.refreshTemplates(initial, emptyList()))
        assertEquals(listOf("Download"), LocalRules.refreshTemplates(initial, emptyList(), true).whitelistDirsList)
    }
    @Test fun `shared folders cannot overlap whites or escape or share self`() {
        val share = SharedFolder.newBuilder().setOwnerPackage("com.owner.app").setSourceDir("Pictures").setTargetDir("Shared").build()
        ManagerValidation.policy(base().toBuilder().addSharedFolders(share).build())
        for (bad in listOf(share.toBuilder().setOwnerPackage("com.example.app").build(), share.toBuilder().setSourceDir("../secret").build())) {
            assertTrue(runCatching { ManagerValidation.policy(base().toBuilder().addSharedFolders(bad).build()) }.isFailure)
        }
        assertTrue(runCatching { ManagerValidation.policy(base().toBuilder().addWhitelistDirs("Shared").addSharedFolders(share).build()) }.isFailure)
    }
    @Test fun `catalog is portable and survives protobuf backup`() {
        val policy = base().toBuilder().addDirectWhitelistDirs("Download").addTemplateIds("photos").build()
        val entry = LocalAppRule.newBuilder().setPackageName("com.example.app").setPolicy(policy).addTemplateIds("photos")
            .setTrusted(true).setNote("本地审阅").addExports(LocalExportRule.newBuilder().setTargetRelative("Pictures/MyApp")).build()
        val backup = ManagerBackup.newBuilder().setFormatVersion(1).addFolderTemplates(photos).addLocalRules(entry).build()
        ManagerValidation.backup(backup)
        assertEquals(backup, ManagerBackup.parseFrom(backup.toByteArray()))
        val wrongUser = entry.toBuilder().setPolicy(policy.toBuilder().setUserId(10)).build()
        assertTrue(runCatching { LocalRules.validateRule(wrongUser, listOf(photos)) }.isFailure)
    }
    @Test fun `duplicate catalog keys and nonrelative export targets are rejected`() {
        val backup = ManagerBackup.newBuilder().setFormatVersion(1).addFolderTemplates(photos).addFolderTemplates(photos).build()
        assertTrue(runCatching { ManagerValidation.backup(backup) }.isFailure)
        val entry = LocalAppRule.newBuilder().setPackageName("com.example.app").setPolicy(base())
            .addExports(LocalExportRule.newBuilder().setTargetRelative("/storage/emulated/0/Pictures")).build()
        assertTrue(runCatching { LocalRules.validateRule(entry, emptyList()) }.isFailure)
    }
    @Test fun `storage roots are derived from package and user rather than arbitrary paths`() {
        val policy = base().toBuilder().setUserId(10).setStorageLocation(StorageLocation.STORAGE_LOCATION_APP_CACHE).build()
        assertEquals("/data/user/10/com.example.app/cache/yg-isolated", LocalRules.root(policy))
        assertEquals("/data/media/10/Android/data/com.example.app/files/yg-isolated", LocalRules.root(policy.toBuilder().setStorageLocation(StorageLocation.STORAGE_LOCATION_EXTERNAL_DATA).build()))
    }

    @Test fun `library files cannot be restored as full configuration`() {
        val library = ManagerBackup.newBuilder().setFormatVersion(1).addFolderTemplates(photos).build()
        ManagerValidation.backup(library)
        assertThrows(IllegalArgumentException::class.java) { ManagerValidation.configurationBackup(library) }
        ManagerValidation.configurationBackup(library.toBuilder()
            .setSettings(yg.storage_isolation.v1.ManagerSettings.getDefaultInstance()).build())
    }

    @Test fun `notification only restore keeps existing rules and launch settings`() {
        val current = ManagerBackup.newBuilder().setFormatVersion(1).addFolderTemplates(photos)
            .setSettings(yg.storage_isolation.v1.ManagerSettings.newBuilder().setStartAtBoot(true)).build()
        val backup = ManagerBackup.newBuilder().setFormatVersion(1)
            .setSettings(yg.storage_isolation.v1.ManagerSettings.newBuilder().setNotifyNewApps(true)).build()
        val restored = restoreLocalConfiguration(current, backup, setOf(RestoreSection.NOTIFICATIONS), emptyList(), 0)
        assertEquals(current.folderTemplatesList, restored.folderTemplatesList)
        assertTrue(restored.settings.startAtBoot)
        assertTrue(restored.settings.notifyNewApps)
    }

    @Test fun `presentation settings restore replaces interface update and fuse fields`() {
        val current = ManagerBackup.newBuilder().setFormatVersion(1)
            .setMonitorConfig(yg.storage_isolation.v1.MonitorConfig.newBuilder()
                .setRetention(yg.storage_isolation.v1.MonitorRetention.MONITOR_RETENTION_DEFAULT))
            .setSettings(yg.storage_isolation.v1.ManagerSettings.newBuilder()
                .setStartAtBoot(true).setThemeMode(0).setLanguageMode(0)).build()
        val backupSettings = yg.storage_isolation.v1.ManagerSettings.newBuilder()
            .setThemeMode(2).setDynamicColor(true).setLanguageMode(2).setUiScale(1.15f)
            .setFuseFixerEnabled(true).setUpdateCheckOnLaunch(true).setUpdateChannel(1)
            .setUpdateRepository("owner/repository").build()
        val backup = ManagerBackup.newBuilder().setFormatVersion(1).setSettings(backupSettings)
            .setMonitorConfig(yg.storage_isolation.v1.MonitorConfig.newBuilder()
                .setRetention(yg.storage_isolation.v1.MonitorRetention.MONITOR_RETENTION_THREE_DAYS)).build()
        val restored = restoreLocalConfiguration(
            current, backup, setOf(RestoreSection.SETTINGS), emptyList(), 0)
        assertEquals(2, restored.settings.themeMode)
        assertTrue(restored.settings.dynamicColor)
        assertEquals(2, restored.settings.languageMode)
        assertEquals(1.15f, restored.settings.uiScale)
        assertTrue(restored.settings.fuseFixerEnabled)
        assertTrue(restored.settings.updateCheckOnLaunch)
        assertEquals(1, restored.settings.updateChannel)
        assertEquals("owner/repository", restored.settings.updateRepository)
        assertEquals(yg.storage_isolation.v1.MonitorRetention.MONITOR_RETENTION_THREE_DAYS,
            restored.monitorConfig.retention)
        assertTrue(restored.settings.startAtBoot)
    }

    @Test fun `export only restore rejects an incompatible isolation location`() {
        val current = ManagerBackup.newBuilder().setFormatVersion(1).build()
        val backup = current.toBuilder().setExportConfig(yg.storage_isolation.v1.ExportEngineConfig.newBuilder()
            .addRules(yg.storage_isolation.v1.ExportRule.newBuilder().setPackageName("com.example.app")
                .setSourceDir("/data/user/0/com.example.app/cache/yg-isolated/Photos")
                .setTargetDir("/storage/emulated/0/Pictures"))).build()
        assertThrows(IllegalArgumentException::class.java) {
            restoreLocalConfiguration(current, backup, setOf(RestoreSection.EXPORT), emptyList(), 0)
        }
        val matched = yg.storage_isolation.v1.ManagerRule.newBuilder().setUid(10123)
            .setPolicy(base().toBuilder().setStorageLocation(StorageLocation.STORAGE_LOCATION_APP_CACHE)).build()
        assertEquals(backup.exportConfig, restoreLocalConfiguration(
            current, backup, setOf(RestoreSection.EXPORT), listOf(matched), 0).exportConfig)
    }

    @Test fun `startup restore uses the destination manager and selected monitor config`() {
        val old = yg.storage_isolation.v1.ManagerSettings.newBuilder().setManagerUid(1010123)
            .setStartAtBoot(true).setEarlyStart(true).setRestoreMonitor(true).setNotifyNewApps(true)
            .setMonitorConfig(yg.storage_isolation.v1.MonitorConfig.newBuilder().addRoots("/storage/emulated/10/Download")).build()
        val local = ManagerBackup.newBuilder()
            .setMonitorConfig(yg.storage_isolation.v1.MonitorConfig.newBuilder().addRoots("/storage/emulated/0/Download")).build()
        val restored = startupSettings(old, local, 10192)
        assertEquals(10192, restored.managerUid)
        assertTrue(restored.startAtBoot && restored.earlyStart && restored.restoreMonitor)
        assertFalse(restored.notifyNewApps)
        assertEquals(listOf("/storage/emulated/0/Download"), restored.monitorConfig.rootsList)
        assertThrows(IllegalArgumentException::class.java) {
            startupSettings(old, ManagerBackup.getDefaultInstance(), 10192)
        }
        val presentationOnly = startupSettings(
            old,
            ManagerBackup.getDefaultInstance(),
            10192,
            requireRestoreTargets = false,
        )
        assertFalse(presentationOnly.restoreMonitor)
        assertEquals(listOf("/storage/emulated/10/Download"), old.monitorConfig.rootsList)

        val configured = old.toBuilder().setRestoreExport(true)
            .setExportConfig(yg.storage_isolation.v1.ExportEngineConfig.newBuilder()
                .addRules(yg.storage_isolation.v1.ExportRule.newBuilder()
                    .setPackageName("com.example.app")
                    .setSourceDir("/data/user/0/com.example.app/cache/yg-isolated")
                    .setTargetDir("/storage/emulated/0/Download")))
            .build()
        val merged = mergePresentationSettings(configured, ManagerBackup.getDefaultInstance())
        val presentation = startupSettings(merged.settings, merged, 10192, requireRestoreTargets = false)
        assertTrue(presentation.restoreExport)
        assertEquals(configured.exportConfig, presentation.exportConfig)
        assertEquals(configured.monitorConfig, presentation.monitorConfig)

        val localWithRules = ManagerBackup.newBuilder().setFormatVersion(1)
            .setExportConfig(configured.exportConfig)
            .setMonitorConfig(yg.storage_isolation.v1.MonitorConfig.newBuilder()
                .addRoots("/storage/emulated/0/DCIM")
                .setRetention(yg.storage_isolation.v1.MonitorRetention.MONITOR_RETENTION_ONE_DAY))
            .build()
        val staleDaemonSettings = yg.storage_isolation.v1.ManagerSettings.newBuilder()
            .setThemeMode(2)
            .setMonitorConfig(yg.storage_isolation.v1.MonitorConfig.newBuilder()
                .setRetention(yg.storage_isolation.v1.MonitorRetention.MONITOR_RETENTION_ONE_MONTH))
            .build()
        val preserved = mergePresentationSettings(staleDaemonSettings, localWithRules)
        assertEquals(localWithRules.exportConfig, preserved.exportConfig)
        assertEquals(listOf("/storage/emulated/0/DCIM"), preserved.monitorConfig.rootsList)
        assertEquals(yg.storage_isolation.v1.MonitorRetention.MONITOR_RETENTION_ONE_MONTH,
            preserved.monitorConfig.retention)
        assertEquals(2, preserved.settings.themeMode)
    }

    @Test fun `multi-user restore remaps installed UIDs and preserves unselected users`() {
        val policy = LocalRules.expand(base().toBuilder().addTemplateIds("photos").build(), listOf(photos))
        val owner = yg.storage_isolation.v1.ManagerRule.newBuilder().setPolicy(policy).setUid(10101).build()
        val secondary = owner.toBuilder().setPolicy(policy.toBuilder().setUserId(10)).setUid(1010101).setDisabled(true).build()
        val snapshot = ManagerBackup.parseFrom(UserRuleBackup.snapshot(listOf(owner, secondary)).toByteArray())
        UserRuleBackup.validate(snapshot)
        assertThrows(IllegalArgumentException::class.java) { ManagerValidation.configurationBackup(snapshot) }
        val mapped = UserRuleBackup.mapRules(snapshot.rulesList, mapOf(10 to mapOf("com.example.app" to 1010123)))
        val result = UserRuleBackup.merge(listOf(owner, secondary), mapped)
        assertEquals(owner, result[0])
        assertEquals(1010123, result[1].uid)
        assertTrue(result[1].disabled)
        assertEquals(listOf("Pictures"), result[1].policy.whitelistDirsList)
        assertEquals(0, result[1].policy.templateIdsCount)
    }

    @Test fun `multi-user backup preserves extended policy through serialization and UID remapping`() {
        val policy = base().toBuilder().setUserId(10)
            .setStorageLocation(StorageLocation.STORAGE_LOCATION_APP_CACHE)
            .addWhitelistDirs("Pictures").setRepairInteraction(true).setRestoreMounts(true)
            .addSharedFolders(SharedFolder.newBuilder().setOwnerPackage("com.example.owner")
                .setSourceDir("Shared").setTargetDir("SharedView").setReadOnly(true))
            .addPathMappings(yg.storage_isolation.v1.PathMapping.newBuilder()
                .setRequestPath("Download/Mapped").setFinalPath("Pictures/Source"))
            .setProvider(yg.storage_isolation.v1.ProviderPolicy.newBuilder()
                .setRestrictMedia(true).setRestrictDownloads(true)
                .setMediaTargetDir("Pictures/Output").setDownloadTargetDir("Download/Output"))
            .build()
        val rule = yg.storage_isolation.v1.ManagerRule.newBuilder()
            .setUid(1010101).setPolicy(policy).setDisabled(true).build()
        val backup = ManagerBackup.parseFrom(UserRuleBackup.snapshot(listOf(rule)).toByteArray())
        val mapped = UserRuleBackup.mapRules(backup.rulesList,
            mapOf(10 to mapOf("com.example.app" to 1010123)))
        assertEquals(listOf(rule.toBuilder().setUid(1010123).build()), mapped)
        assertTrue(UserRuleBackup.mapRules(backup.rulesList,
            mapOf(0 to mapOf("com.example.app" to 10123))).isEmpty())
        assertThrows(IllegalArgumentException::class.java) {
            UserRuleBackup.mapRules(backup.rulesList,
                mapOf(10 to mapOf("com.example.app" to 10123)))
        }
    }

    @Test fun `storage move rebases only the selected app paths and avoids duplicate monitor coverage`() {
        val old = base()
        val moved = old.toBuilder().setStorageLocation(StorageLocation.STORAGE_LOCATION_APP_CACHE).build()
        val oldRoot = LocalRules.root(old)
        val newRoot = LocalRules.root(moved)
        val export = yg.storage_isolation.v1.ExportRule.newBuilder().setPackageName(old.packageName)
            .setSourceDir("$oldRoot/Photos").setTargetDir("/storage/emulated/0/Pictures/Test").build()
        val sibling = "$oldRoot.other/Photos"
        val config = ManagerBackup.newBuilder().setFormatVersion(1)
            .setExportConfig(yg.storage_isolation.v1.ExportEngineConfig.newBuilder().addRules(export))
            .setMonitorConfig(yg.storage_isolation.v1.MonitorConfig.newBuilder()
                .addRoots("$oldRoot/Photos").addRoots(newRoot).addRoots(sibling)).build()
        val restored = LocalRules.moveStoragePaths(config, old, moved)
        ManagerValidation.backup(restored)
        assertEquals(export.toBuilder().setSourceDir("$newRoot/Photos").build(), restored.exportConfig.getRules(0))
        assertEquals(listOf(newRoot, sibling), restored.monitorConfig.rootsList)
    }

    @Test fun `migration uses explicit private roots and rejects a shared destination`() {
        val policy = base().toBuilder().setUserId(10).addWhitelistDirs("Download")
            .setStorageLocation(StorageLocation.STORAGE_LOCATION_APP_CACHE).build()
        val request = migrationRequest(policy, StorageLocation.STORAGE_LOCATION_MANAGED, "Photos", "Recovered", false)
        assertTrue(request.source.hasStorageLocation())
        assertEquals(StorageLocation.STORAGE_LOCATION_MANAGED, request.source.storageLocation)
        assertEquals(StorageLocation.STORAGE_LOCATION_APP_CACHE, request.target.storageLocation)
        assertEquals(10, request.target.userId)
        assertFalse(request.target.sharedStorage)
        assertTrue(migrationRequest(policy, null, "Download/old.jpg", "Recovered", false).source.sharedStorage)
        assertThrows(IllegalArgumentException::class.java) {
            migrationRequest(policy, null, "Download/old.jpg", "Download/restored.jpg", false)
        }
        assertThrows(IllegalArgumentException::class.java) {
            migrationRequest(policy, policy.storageLocation, "Photos", "Recovered", true)
        }
    }
}
