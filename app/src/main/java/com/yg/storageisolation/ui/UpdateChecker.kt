package com.yg.storageisolation.ui

import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import org.json.JSONArray
import org.json.JSONObject
import org.json.JSONTokener

data class UpdateAsset(
    val name: String,
    val downloadUrl: String,
    val sizeBytes: Long,
)

data class UpdateInfo(
    val version: String,
    val releaseUrl: String,
    val notes: String,
    val apkAsset: UpdateAsset? = null,
    val zygiskAsset: UpdateAsset? = null,
)

internal object UpdateChecker {
    const val DEFAULT_REPOSITORY = "wannenqingnian/storage-isolation"

    fun effectiveRepository(value: String): String =
        value.trim().ifEmpty { DEFAULT_REPOSITORY }

    fun normalizeRepository(value: String): String {
        val text = value.trim().removeSuffix("/")
        require(text.isNotEmpty()) { "请先填写 GitHub 发布仓库，例如 owner/repository" }
        val match = Regex("""(?:https?://github\.com/)?([A-Za-z0-9_.-]+)/([A-Za-z0-9_.-]+)(?:/releases.*)?$""")
            .matchEntire(text) ?: throw IllegalArgumentException("更新源应填写为 owner/repository")
        return "${match.groupValues[1]}/${match.groupValues[2]}"
    }

    fun isNewer(latest: String, current: String): Boolean {
        fun versionParts(value: String): List<Int> = value.trim().removePrefix("v").substringBefore('-')
            .split('.').map { part -> part.takeWhile(Char::isDigit).toIntOrNull() ?: 0 }
        val left = versionParts(latest)
        val right = versionParts(current)
        for (index in 0 until maxOf(left.size, right.size)) {
            val difference = (left.getOrNull(index) ?: 0) - (right.getOrNull(index) ?: 0)
            if (difference != 0) return difference > 0
        }
        return false
    }

    fun selectAssets(assets: List<UpdateAsset>): Pair<UpdateAsset?, UpdateAsset?> {
        val valid = assets.filter { it.name.isNotBlank() && it.downloadUrl.startsWith("https://") }
        val apks = valid.filter { it.name.endsWith(".apk", ignoreCase = true) }
        val apk = apks.firstOrNull { it.name.contains("compact", ignoreCase = true) }
            ?: apks.firstOrNull { it.name.contains("release", ignoreCase = true) }
            ?: apks.firstOrNull()
        val zips = valid.filter { it.name.endsWith(".zip", ignoreCase = true) }
        val zygisk = zips.firstOrNull {
            it.name.contains("zygisk", ignoreCase = true) ||
                it.name.contains("yg-storage-isolation", ignoreCase = true)
        } ?: zips.firstOrNull()
        return apk to zygisk
    }

    private fun parseAssets(array: JSONArray?): List<UpdateAsset> {
        if (array == null) return emptyList()
        return buildList {
            for (index in 0 until array.length()) {
                val item = array.optJSONObject(index) ?: continue
                val name = item.optString("name")
                val downloadUrl = item.optString("browser_download_url")
                val size = item.optLong("size", -1L)
                if (name.isNotBlank() && downloadUrl.startsWith("https://")) {
                    add(UpdateAsset(name, downloadUrl, size))
                }
            }
        }
    }

    fun check(repository: String, prerelease: Boolean, currentVersion: String): UpdateInfo? {
        val repo = normalizeRepository(repository)
        val endpoint = if (prerelease) {
            "https://api.github.com/repos/$repo/releases?per_page=20"
        } else {
            "https://api.github.com/repos/$repo/releases/latest"
        }
        val connection = (URL(endpoint).openConnection() as HttpURLConnection).apply {
            requestMethod = "GET"
            connectTimeout = 10_000
            readTimeout = 10_000
            setRequestProperty("Accept", "application/vnd.github+json")
            setRequestProperty("User-Agent", "Storage-Isolation-Update-Checker")
        }
        try {
            if (connection.responseCode != HttpURLConnection.HTTP_OK) {
                throw IOException("更新服务返回 HTTP ${connection.responseCode}")
            }
            val text = connection.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
            val release = if (text.trimStart().startsWith("[")) {
                val array = JSONTokener(text).nextValue() as JSONArray
                (0 until array.length()).map { array.getJSONObject(it) }
                    .firstOrNull { !it.optBoolean("draft", false) }
                    ?: return null
            } else {
                JSONTokener(text).nextValue() as JSONObject
            }
            if (release.optBoolean("draft", false) || (release.optBoolean("prerelease", false) && !prerelease)) return null
            val version = release.optString("tag_name").ifEmpty { release.optString("name") }
            val url = release.optString("html_url")
            require(version.isNotEmpty() && url.startsWith("https://")) { "更新响应缺少版本或发布地址" }
            if (!isNewer(version, currentVersion)) return null
            val (apkAsset, zygiskAsset) = selectAssets(parseAssets(release.optJSONArray("assets")))
            return UpdateInfo(
                version = version,
                releaseUrl = url,
                notes = release.optString("body"),
                apkAsset = apkAsset,
                zygiskAsset = zygiskAsset,
            )
        } finally {
            connection.disconnect()
        }
    }

    fun downloadAsset(
        downloadUrl: String,
        destination: File,
        expectedSize: Long = -1L,
        onProgress: (downloaded: Long, total: Long) -> Unit,
    ): File {
        require(downloadUrl.startsWith("https://")) { "无效的下载地址" }
        destination.parentFile?.mkdirs()
        if (destination.isFile && expectedSize > 0 && destination.length() == expectedSize) {
            onProgress(expectedSize, expectedSize)
            return destination
        }
        var currentUrl = downloadUrl
        var connection: HttpURLConnection? = null
        try {
            for (hop in 0 until 6) {
                val conn = (URL(currentUrl).openConnection() as HttpURLConnection).apply {
                    requestMethod = "GET"
                    instanceFollowRedirects = false
                    connectTimeout = 15_000
                    readTimeout = 30_000
                    setRequestProperty("User-Agent", "Storage-Isolation-Update-Checker")
                    setRequestProperty("Accept", "application/octet-stream")
                }
                val code = conn.responseCode
                if (code in setOf(301, 302, 303, 307, 308)) {
                    val location = conn.getHeaderField("Location")
                    conn.disconnect()
                    if (location.isNullOrBlank()) throw IOException("下载重定向缺少目标地址")
                    currentUrl = URL(URL(currentUrl), location).toString()
                    continue
                }
                connection = conn
                if (code != HttpURLConnection.HTTP_OK) {
                    throw IOException("下载失败，服务器返回 HTTP $code")
                }
                break
            }
            val active = connection ?: throw IOException("下载重定向次数过多")
            val total = active.contentLengthLong.takeIf { it > 0 } ?: expectedSize
            val part = File(destination.parentFile, "${destination.name}.part")
            part.delete()
            var downloaded = 0L
            try {
                active.inputStream.use { input ->
                    FileOutputStream(part).use { output ->
                        val buffer = ByteArray(16 * 1024)
                        var lastReported = 0L
                        while (true) {
                            if (Thread.currentThread().isInterrupted) throw IOException("下载已取消")
                            val read = input.read(buffer)
                            if (read < 0) break
                            output.write(buffer, 0, read)
                            downloaded += read
                            if (downloaded - lastReported >= 64 * 1024 || (total > 0 && downloaded >= total)) {
                                lastReported = downloaded
                                onProgress(downloaded, total)
                            }
                        }
                        output.flush()
                    }
                }
                if (expectedSize > 0 && downloaded != expectedSize) {
                    throw IOException("安装包大小不完整（已下载 $downloaded / $expectedSize 字节）")
                }
                if (destination.exists()) destination.delete()
                if (!part.renameTo(destination)) {
                    part.copyTo(destination, overwrite = true)
                    part.delete()
                }
                onProgress(downloaded, if (total > 0) total else downloaded)
                return destination
            } catch (error: Throwable) {
                part.delete()
                throw error
            }
        } finally {
            connection?.disconnect()
        }
    }
}
