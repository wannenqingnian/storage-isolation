package com.yg.storageisolation.compatibility

import android.os.Build
import android.system.Os
import java.io.File

/**
 * Runtime capability detection for the storage stack.
 *
 * The isolation engine has to behave differently across Android 11 to 16 and
 * across vendors. Relying on `SDK_INT` alone is not sufficient: the relevant
 * differences are the FUSE implementation, the presence of the MediaProvider
 * pass-through mount and whether the device still exposes sdcardfs.
 *
 * Every check in this class reads live system state. Nothing is cached across
 * process restarts on purpose, because the storage stack can be remounted by
 * the system while the app is running.
 */
object StorageCapabilities {

    /** Result of inspecting the current mount layout. */
    data class MountLayout(
        /** True when a pass-through mount for the media provider exists. */
        val hasMediaPassThrough: Boolean,
        /** True when a runtime default emulated mount exists. */
        val hasRuntimeDefault: Boolean,
        /** True when a runtime write emulated mount exists. */
        val hasRuntimeWrite: Boolean,
        /** True when /mnt/user/<user>/emulated/<user> exists. */
        val hasUserEmulated: Boolean,
        /** True when the legacy /storage/emulated/<user> exists. */
        val hasStorageEmulated: Boolean,
        /** Filesystem types of the discovered emulated mounts. */
        val filesystemTypes: Set<String>,
    ) {
        /**
         * Picks the mount point that should act as the isolation root.
         *
         * The order follows the Android storage architecture: pass-through is
         * the view the media provider uses, runtime mounts are the ones that
         * actually carry the data and /storage/emulated is the legacy
         * fallback.
         */
        fun preferredIsolationRoot(userId: Int): String? {
            val candidates = listOf(
                "/mnt/pass_through/$userId/emulated/$userId",
                "/mnt/runtime/default/emulated/$userId",
                "/mnt/runtime/write/emulated/$userId",
                "/mnt/user/$userId/emulated/$userId",
                "/storage/emulated/$userId",
            )
            return candidates.firstOrNull { File(it).exists() }
        }
    }

    /** True when the device uses the FUSE based external storage. */
    val usesFuse: Boolean
        get() = SystemProperties.getBoolean("persist.sys.fuse", true)

    /**
     * True when the legacy sdcardfs implementation is still enabled.
     *
     * sdcardfs was removed in Android 11 and only exists on a few vendor
     * builds that kept the old implementation alive.
     */
    val usesSdcardfs: Boolean
        get() = SystemProperties.getBoolean("external_storage.sdcardfs.enabled", false)

    /** The Android release name, for diagnostics. */
    val releaseName: String
        get() = Build.VERSION.RELEASE ?: "unknown"

    /** The SDK level of the running system. */
    val sdkInt: Int
        get() = Build.VERSION.SDK_INT

    /**
     * True when the device supports private space, which is an Android 15
     * feature that changes how per-app storage is provisioned.
     */
    val supportsPrivateSpace: Boolean
        get() = sdkInt >= 35

    /**
     * True when the platform exposes the granular media permissions that were
     * introduced with Android 13.
     */
    val hasGranularMediaPermissions: Boolean
        get() = sdkInt >= 33

    /**
     * True when the platform exposes the partial photo and video access
     * permissions that were introduced with Android 14.
     */
    val hasPartialMediaAccess: Boolean
        get() = sdkInt >= 34

    /**
     * Inspects the mount layout of the current process.
     *
     * The mount table is read from /proc/self/mountinfo, which is the same
     * source the daemon uses for its decisions.
     */
    fun inspectMountLayout(userId: Int): MountLayout {
        var passThrough = false
        var runtimeDefault = false
        var runtimeWrite = false
        var userEmulated = false
        var storageEmulated = false
        val fsTypes = mutableSetOf<String>()

        val mountInfo = File("/proc/self/mountinfo")
        if (!mountInfo.canRead()) {
            return MountLayout(
                hasMediaPassThrough = false,
                hasRuntimeDefault = false,
                hasRuntimeWrite = false,
                hasUserEmulated = false,
                hasStorageEmulated = false,
                filesystemTypes = emptySet(),
            )
        }

        mountInfo.forEachLine { line ->
            // mountinfo: id parent major:minor root mountpoint options ... - fstype source super
            val separator = line.indexOf(" - ")
            if (separator < 0) return@forEachLine

            val left = line.substring(0, separator).split(" ")
            if (left.size < 5) return@forEachLine
            val mountPoint = left[4]

            val right = line.substring(separator + 3).split(" ")
            val fsType = right.getOrNull(0) ?: return@forEachLine
            if (mountPoint.contains("/emulated/")) {
                fsTypes.add(fsType)
            }

            when {
                mountPoint.startsWith("/mnt/pass_through/") -> passThrough = true
                mountPoint.startsWith("/mnt/runtime/default/") -> runtimeDefault = true
                mountPoint.startsWith("/mnt/runtime/write/") -> runtimeWrite = true
                mountPoint.startsWith("/mnt/user/") -> userEmulated = true
                mountPoint.startsWith("/storage/emulated/") -> storageEmulated = true
            }
        }

        return MountLayout(
            hasMediaPassThrough = passThrough,
            hasRuntimeDefault = runtimeDefault,
            hasRuntimeWrite = runtimeWrite,
            hasUserEmulated = userEmulated,
            hasStorageEmulated = storageEmulated,
            filesystemTypes = fsTypes,
        )
    }

    /**
     * True when the running system can host a mount namespace based
     * isolation.
     *
     * The check is a runtime capability probe rather than a version check:
     * the namespace support is a property of the kernel, not of the Android
     * release.
     */
    fun supportsMountNamespaces(): Boolean {
        val self = File("/proc/self/ns/mnt")
        if (!self.exists()) {
            return false
        }
        return try {
            // A system without mount namespace support has no
            // /proc/<pid>/ns/mnt entry; reading it fails.
            Os.readlink("/proc/self/ns/mnt")
            true
        } catch (e: Exception) {
            false
        }
    }

    /**
     * True when the device uses a 16 KB memory page size.
     *
     * Android 15 introduced the requirement that apps and native libraries
     * support 16 KB pages. The page size is read from the kernel rather than
     * derived from the Android version.
     */
    val uses16KbPages: Boolean
        get() = try {
            val pageSize = File("/sys/kernel/mm/page_hsize")
            if (pageSize.exists()) {
                pageSize.readText().trim().toInt() >= 16
            } else {
                false
            }
        } catch (e: Exception) {
            false
        }
}

/**
 * Minimal reader for system properties.
 *
 * `android.os.SystemProperties` is a hidden API. Reading it through
 * reflection keeps the app free of a compile time dependency on the hidden
 * SDK. When the call fails the property is reported as absent, which makes
 * the caller fall back to its default.
 */
private object SystemProperties {

    /** Lazily resolved `SystemProperties.get(String, String)` handle. */
    private val getMethod: java.lang.reflect.Method? by lazy {
        try {
            Class.forName("android.os.SystemProperties")
                .getMethod("get", String::class.java, String::class.java)
        } catch (e: Throwable) {
            null
        }
    }

    fun get(key: String, defaultValue: String): String {
        val method = getMethod ?: return defaultValue
        return try {
            method.invoke(null, key, defaultValue) as? String ?: defaultValue
        } catch (e: Throwable) {
            defaultValue
        }
    }

    fun getBoolean(key: String, defaultValue: Boolean): Boolean {
        val value = get(key, if (defaultValue) "1" else "0")
        return value == "1" || value.equals("true", ignoreCase = true)
    }
}
