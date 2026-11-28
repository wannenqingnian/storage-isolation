package com.yg.storageisolation.ui

import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import org.json.JSONObject
import org.json.JSONTokener

data class UpdateInfo(
    val version: String,
    val releaseUrl: String,
    val notes: String,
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
                val array = JSONTokener(text).nextValue() as org.json.JSONArray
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
            return if (isNewer(version, currentVersion)) UpdateInfo(version, url, release.optString("body")) else null
        } finally {
            connection.disconnect()
        }
    }
}
