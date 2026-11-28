package com.yg.storageisolation.ui

import androidx.compose.ui.graphics.ImageBitmap
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertSame
import org.junit.Assert.assertTrue
import org.junit.Test
import yg.storage_isolation.v1.ExportEngineConfig
import yg.storage_isolation.v1.ExportRule
import yg.storage_isolation.v1.IsolationPolicy
import yg.storage_isolation.v1.ManagerBackup
import yg.storage_isolation.v1.ManagerRule
import yg.storage_isolation.v1.MonitorConfig
import yg.storage_isolation.v1.MonitorRetention

class ManagerValidationTest {
    @Test fun `daemon version accepts current and newer compatible daemons`() {
        assertFalse(ManagerValidation.isSupportedDaemonVersion("0.8.0"))
        assertFalse(ManagerValidation.isSupportedDaemonVersion("0.8.3"))
        assertFalse(ManagerValidation.isSupportedDaemonVersion(""))
        assertTrue(ManagerValidation.isSupportedDaemonVersion("0.8.4"))
        assertTrue(ManagerValidation.isSupportedDaemonVersion("0.8.5"))
        assertTrue(ManagerValidation.isSupportedDaemonVersion("0.8.5-dev"))
        assertTrue(ManagerValidation.isSupportedDaemonVersion("0.9.0"))
    }

    @Test fun `quoted directories require a compatible installed module including automatic rules`() {
        val old = yg.storage_isolation.v1.ManagerRules.newBuilder().setModuleInstalled(true).setModuleVersion("0.8.1-dev").build()
        val rule = validRule().toBuilder().setPolicy(validRule().policy.toBuilder().clearWhitelistDirs().addWhitelistDirs("My Documents")).build()
        assertTrue(runCatching { ManagerValidation.requireRuleFormatSupport(old, listOf(rule)) }.isFailure)
        ManagerValidation.requireRuleFormatSupport(old, listOf(validRule()))
        ManagerValidation.requireRuleFormatSupport(old.toBuilder().setModuleVersion("0.8.2-dev").build(), listOf(rule))
        ManagerValidation.requireRuleFormatSupport(old.toBuilder().setModuleVersion("0.9.0-dev").build(), listOf(rule))
        assertTrue(runCatching { ManagerValidation.requireRuleFormatSupport(old.toBuilder().clearModuleVersion().build(), listOf(rule)) }.isFailure)
    }
    private fun validRule() = ManagerRule.newBuilder().setUid(10192).setPolicy(IsolationPolicy.newBuilder()
        .setPackageName("com.example.app").setUserId(0).addWhitelistDirs("DCIM")).build()

    private fun export(source: String, target: String) = ExportRule.newBuilder().setPackageName("com.example.app")
        .setSourceDir(source).setTargetDir(target).build()

    @Test fun `mapping editor validates paths and preserves backup fields`() {
        val mappings = ManagerValidation.mappings("Mapped/Probe -> Pictures/Album")
        val policy = validRule().policy.toBuilder().addAllPathMappings(mappings).build()
        ManagerValidation.policy(policy)
        assertEquals(mappings, IsolationPolicy.parseFrom(policy.toByteArray()).pathMappingsList)
        for (line in listOf("Mapped -> ../escape", "Mapped -> Mapped")) {
            assertTrue(runCatching {
                ManagerValidation.policy(validRule().policy.toBuilder()
                    .addAllPathMappings(ManagerValidation.mappings(line)).build())
            }.isFailure)
        }
    }
    @Test fun `rejects traversal and ambiguous paths`() {
        for (path in listOf("../x", "a/../x", "a/./x", "a//x", "/a", "a/", "a\\x", "a\u0000x")) {
            assertFalse(path, ManagerValidation.relative(path))
        }
        assertTrue(ManagerValidation.relative("Pictures/相册 1"))
        assertTrue(ManagerValidation.absolute("/storage/emulated/0"))
        assertFalse(ManagerValidation.absolute("/"))
    }

    @Test fun `path membership has a component boundary`() {
        assertTrue(ManagerValidation.within("/data/app", "/data/app/file"))
        assertFalse(ManagerValidation.within("/data/app", "/data/application"))
    }

    @Test fun `normalizes editor lines and rejects duplicates`() {
        assertEquals(listOf("DCIM", "Pictures"), ManagerValidation.whitelist(" DCIM \n\nPictures"))
        assertTrue(runCatching { ManagerValidation.whitelist("DCIM\nDCIM") }.isFailure)
        assertEquals(listOf("Pictures", "My Documents"), ManagerValidation.whitelist("Pictures\nMy Documents"))
        assertTrue(runCatching { ManagerValidation.whitelist("../x") }.isFailure)
    }

    @Test fun `wildcard exclusions and readonly rules match native policy`() {
        assertEquals(listOf("Pictures/*", "!Pictures/Private"), ManagerValidation.whitelist("Pictures/*\n!Pictures/Private"))
        assertEquals(listOf("Music/*", "Photo?.jpg"), ManagerValidation.readonly("Music/*\nPhoto?.jpg"))
        assertTrue(runCatching { ManagerValidation.whitelist("!Pictures/Private") }.isFailure)
        assertTrue(runCatching { ManagerValidation.whitelist("!") }.isFailure)
        assertTrue(runCatching { ManagerValidation.whitelist("Pictures/*\nPictures/*") }.isFailure)
        assertTrue(runCatching { ManagerValidation.readonly("!Music/Private") }.isFailure)
        assertTrue(runCatching { ManagerValidation.readonly("../Music") }.isFailure)
        assertFalse(ManagerValidation.relative("Pictures/*"))
        assertFalse(ManagerValidation.relative("!Pictures"))
    }

    @Test fun `backup rule UID must match user`() {
        ManagerValidation.rule(validRule())
        assertTrue(runCatching { ManagerValidation.rule(validRule().toBuilder().setUid(99000).build()) }.isFailure)
        assertTrue(runCatching { ManagerValidation.rule(validRule().toBuilder()
            .setPolicy(validRule().policy.toBuilder().setUserId(1)).build()) }.isFailure)
    }

    @Test fun `backup cannot hide empty or newline whitelist entries`() {
        for (value in listOf("", "a\nb", " DCIM")) {
            val rule = validRule().toBuilder().setPolicy(validRule().policy.toBuilder().clearWhitelistDirs().addWhitelistDirs(value)).build()
            assertTrue(runCatching { ManagerValidation.rule(rule) }.isFailure)
        }
    }

    @Test fun `rejects cross rule export loops`() {
        val config = ExportEngineConfig.newBuilder().addRules(export("/source/a", "/target/a"))
            .addRules(export("/source/b", "/source/a/loop")).build()
        assertTrue(runCatching { ManagerValidation.exports(config) }.isFailure)
    }

    @Test fun `rejects ambiguous nested export mappings`() {
        val config = ExportEngineConfig.newBuilder().addRules(export("/source/a", "/target/a"))
            .addRules(export("/source/a/nested", "/target/b")).build()
        assertTrue(runCatching { ManagerValidation.exports(config) }.isFailure)
    }

    @Test fun `backup version and duplicate app rules are rejected`() {
        assertTrue(runCatching { ManagerValidation.backup(ManagerBackup.getDefaultInstance()) }.isFailure)
        val backup = ManagerBackup.newBuilder().setFormatVersion(1).addRules(validRule()).addRules(validRule()).build()
        assertTrue(runCatching { ManagerValidation.backup(backup) }.isFailure)
    }

    @Test fun `nested monitor roots and excessive buffers are rejected`() {
        val roots = MonitorConfig.newBuilder().addRoots("/storage/emulated/0").addRoots("/storage/emulated/0/DCIM")
        val backup = ManagerBackup.newBuilder().setFormatVersion(1).setMonitorConfig(roots).build()
        assertTrue(runCatching { ManagerValidation.backup(backup) }.isFailure)
        assertTrue(runCatching { ManagerValidation.backup(backup.toBuilder().setMonitorConfig(
            MonitorConfig.newBuilder().setMaxEvents(4097)).build()) }.isFailure)
    }

    @Test fun `backup preserves supported configuration through serialization`() {
        val backup = ManagerBackup.newBuilder().setFormatVersion(1).addRules(validRule())
            .setExportConfig(ExportEngineConfig.newBuilder().addRules(export("/source/a", "/target/a")))
            .setMonitorConfig(MonitorConfig.newBuilder().addRoots("/storage/emulated/0/Download")).build()
        val parsed = ManagerBackup.parseFrom(backup.toByteArray())
        ManagerValidation.backup(parsed)
        assertEquals(backup, parsed)
    }

    @Test fun `default normalization avoids false active configuration mismatch`() {
        val config = ExportEngineConfig.newBuilder().addRules(export("/source/a", "/target/a")).build()
        assertEquals(config.toBuilder().setMaxQueueEvents(1024).setMaxWatches(4096)
            .setLogMaxBytes(1048576).setLogMaxFiles(3).build(), ManagerValidation.effectiveExports(config))
        val monitor = MonitorConfig.newBuilder().addRoots("/source/a").build()
        assertEquals(monitor.toBuilder().setMaxEvents(1024).setMaxWatches(2048).build(), ManagerValidation.effectiveMonitor(monitor))
    }

    @Test fun `monitor retention accepts supported values and rejects unknown enum values`() {
        for (value in MonitorRetention.values().filter { it != MonitorRetention.UNRECOGNIZED }) {
            val config = MonitorConfig.newBuilder().addRoots("/storage/emulated/0")
                .setRetention(value).build()
            ManagerValidation.backup(MonitorConfig.newBuilder().addRoots("/storage/emulated/0").build()
                .let { ManagerBackup.newBuilder().setFormatVersion(1).setMonitorConfig(config).build() })
        }
        val invalid = MonitorConfig.newBuilder().addRoots("/storage/emulated/0")
            .setRetentionValue(99).build()
        assertTrue(runCatching {
            ManagerValidation.backup(ManagerBackup.newBuilder().setFormatVersion(1).setMonitorConfig(invalid).build())
        }.isFailure)
    }

    @Test fun `themeMode accepts liquid glass and rejects out of range values`() {
        for (mode in 0..3) {
            val backup = ManagerBackup.newBuilder().setFormatVersion(1)
                .setSettings(yg.storage_isolation.v1.ManagerSettings.newBuilder().setThemeMode(mode).build())
                .build()
            ManagerValidation.backup(backup)
        }
        val invalid = ManagerBackup.newBuilder().setFormatVersion(1)
            .setSettings(yg.storage_isolation.v1.ManagerSettings.newBuilder().setThemeMode(4).build())
            .build()
        assertTrue(runCatching { ManagerValidation.backup(invalid) }.isFailure)
    }

    @Test fun `normalizeMonitorRoots strips nesting and blanks cleanly`() {
        val result = normalizeMonitorRoots(
            "/storage/emulated/0",
            listOf("", "Pictures", "Pictures/WeChat", "Download/", "DCIM", "Pictures"),
        )
        assertEquals(
            listOf("/storage/emulated/0/DCIM", "/storage/emulated/0/Download", "/storage/emulated/0/Pictures"),
            result,
        )
        val backup = ManagerBackup.newBuilder().setFormatVersion(1)
            .setMonitorConfig(MonitorConfig.newBuilder().addAllRoots(result).build())
            .build()
        ManagerValidation.backup(backup)
    }

    @Test fun `mergeAppIcons preserves earlier batch icons across batches`() {
        fun fakeIcon(label: String): ImageBitmap {
            lateinit var proxy: ImageBitmap
            proxy = java.lang.reflect.Proxy.newProxyInstance(
                ImageBitmap::class.java.classLoader,
                arrayOf(ImageBitmap::class.java),
            ) { _, method, args ->
                when (method.name) {
                    "equals" -> args?.getOrNull(0) === proxy
                    "hashCode" -> System.identityHashCode(proxy)
                    "toString" -> label
                    else -> null
                }
            } as ImageBitmap
            return proxy
        }
        val iconA = fakeIcon("A")
        val iconB = fakeIcon("B")
        val initial = listOf(
            ManagedApp("Alpha", "com.example.a", 10001, false, null),
            ManagedApp("Beta", "com.example.b", 10002, false, null),
        )
        val afterBatch1 = mergeAppIcons(initial, mapOf("com.example.a" to iconA))
        val afterBatch2 = mergeAppIcons(afterBatch1, mapOf("com.example.b" to iconB))
        assertNotNull(afterBatch2[0].icon)
        assertNotNull(afterBatch2[1].icon)
        assertSame(iconA, afterBatch2[0].icon)
        assertSame(iconB, afterBatch2[1].icon)
    }

    @Test fun `buildPathMappingOrNull and PolicyDraft readonly selection validate cleanly`() {
        val valid = buildPathMappingOrNull(" Download ", " Pictures/Mapped ", emptySet()).getOrThrow()
        assertEquals("Download", valid.requestPath)
        assertEquals("Pictures/Mapped", valid.finalPath)

        assertTrue(buildPathMappingOrNull("Download", "Download", emptySet()).isFailure)
        assertTrue(buildPathMappingOrNull("Download", "Pictures", setOf("Download")).isFailure)
        assertTrue(buildPathMappingOrNull(".yg-internal", "Pictures", emptySet()).isFailure)

        val draft = PolicyDraft(IsolationPolicy.getDefaultInstance())
        draft.pathMappings += valid
        draft.setReadonlySelection(listOf(" Pictures ", "Download", "Pictures"))
        draft.mediaTarget = " Pictures/AppMedia "
        draft.downloadTarget = " Download/AppFiles "
        val built = draft.build("com.example.test", 0, emptyList())
        assertEquals(listOf("Pictures", "Download"), built.readonlyDirsList)
        assertEquals("Pictures/AppMedia", built.provider.mediaTargetDir)
        assertEquals("Download/AppFiles", built.provider.downloadTargetDir)
        assertEquals(1, built.pathMappingsCount)
    }

    @Test fun `extractPublicRelativeFolder resolves public subdirs safely`() {
        assertEquals("Download", extractPublicRelativeFolder("/storage/emulated/0/Download/report.pdf", false))
        assertEquals("Pictures/Screenshots", extractPublicRelativeFolder("/storage/emulated/0/Pictures/Screenshots", true))
        assertEquals("DCIM/Camera", extractPublicRelativeFolder("/storage/emulated/10/DCIM/Camera/IMG_001.jpg", false))
        assertEquals(null, extractPublicRelativeFolder("/storage/emulated/0/topfile.txt", false))
        assertEquals(null, extractPublicRelativeFolder("/storage/emulated/0", true))
        assertEquals(null, extractPublicRelativeFolder("content://media/external/images/media/1", false))
        assertEquals(null, extractPublicRelativeFolder("/storage/emulated/0/.yg-internal/secret", true))
    }

    @Test fun `splitLogSections parses upgraded diagnostic bundle sections`() {
        val raw = """
            [device env]
            kernel: Linux 6.6
            selinux: Enforcing

            [storage mounts]
            /storage/emulated/0 fuse

            [native tombstones]
            --- tombstone_01 ---
            signal 11 (SIGSEGV)
        """.trimIndent()
        val sections = com.yg.storageisolation.daemon.DaemonLauncher.splitLogSections(raw)
        assertTrue(sections["device env"].orEmpty().contains("Enforcing"))
        assertTrue(sections["storage mounts"].orEmpty().contains("/storage/emulated/0"))
        assertTrue(sections["native tombstones"].orEmpty().contains("SIGSEGV"))
    }

    @Test fun `googleStandardTemplates and findRelatedAppsForIsolation work cleanly`() {
        val templates = LocalRules.googleStandardTemplates()
        assertEquals(3, templates.size)
        val std = templates.first { it.id == "android_standard_public" }
        assertTrue(std.whitelistDirsList.containsAll(listOf("DCIM", "Pictures", "Download", "Documents", "Movies", "Music")))
        val backup = ManagerBackup.newBuilder().setFormatVersion(1).addAllFolderTemplates(templates).build()
        LocalRules.validate(backup)

        val sysA = ManagedApp("SysGallery", "com.oplus.gallery", 10100, true, null, true)
        val sysB = ManagedApp("SysCamera", "com.oplus.camera", 10101, true, null, true)
        val sharedUidApp = ManagedApp("SysHelper", "com.vendor.helper", 10100, true, null, false)
        val unrelated = ManagedApp("OtherApp", "com.thirdparty.app", 10200, false, null, true)
        val related = findRelatedAppsForIsolation(sysA, listOf(sysA, sysB, sharedUidApp, unrelated), emptyList())
        assertTrue(related.any { it.app.packageName == "com.vendor.helper" })
        assertTrue(related.any { it.app.packageName == "com.oplus.camera" })
        assertTrue(related.none { it.app.packageName == "com.thirdparty.app" })
    }

    @Test fun `filterAndSortApps handles trailing spaces, system-only mode, and sorting`() {
        val userIso = ManagedApp("Alpha", "com.user.alpha", 10100, false, null, true)
        val userUniso = ManagedApp("WeChat", "com.tencent.mm", 10101, false, null, true)
        val sysUniso = ManagedApp("SystemUI", "com.android.systemui", 10102, true, null, false)
        val sysIso = ManagedApp("Gallery", "com.oplus.gallery", 10103, true, null, true)
        val rules = mapOf(
            userIso.packageName to ManagerRule.newBuilder().setUid(10100).setDisabled(false).build(),
            sysIso.packageName to ManagerRule.newBuilder().setUid(10103).setDisabled(false).build(),
        )
        val apps = listOf(userUniso, sysUniso, userIso, sysIso)

        // Trailing spaces + multi-token search must match
        assertTrue(matchesAppQuery(userUniso, " wechat  tencent "))
        assertTrue(!matchesAppQuery(userUniso, "wechat alipay"))

        // Default sourceFilter=0 shows user apps + configured system apps
        val defaultList = filterAndSortApps(apps, AppFilterOptions(sourceFilter = 0), { rules[it.packageName] }, { false }, emptySet())
        assertEquals(listOf("com.user.alpha", "com.oplus.gallery", "com.tencent.mm"), defaultList.map { it.packageName })

        // sourceFilter=1 shows ONLY system apps
        val systemOnly = filterAndSortApps(apps, AppFilterOptions(sourceFilter = 1), { rules[it.packageName] }, { false }, emptySet())
        assertEquals(listOf("com.oplus.gallery", "com.android.systemui"), systemOnly.map { it.packageName })

        // sortMode=1 sorts alphabetically A-Z, and sortDescending reverses it
        val byName = filterAndSortApps(apps, AppFilterOptions(sourceFilter = 2, sortMode = 1), { rules[it.packageName] }, { false }, emptySet())
        assertEquals(listOf("Alpha", "Gallery", "SystemUI", "WeChat"), byName.map { it.name })
        val byNameDesc = filterAndSortApps(apps, AppFilterOptions(sourceFilter = 2, sortMode = 1, sortDescending = true), { rules[it.packageName] }, { false }, emptySet())
        assertEquals(listOf("WeChat", "SystemUI", "Gallery", "Alpha"), byNameDesc.map { it.name })
    }
}
