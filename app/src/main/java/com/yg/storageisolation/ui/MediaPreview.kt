package com.yg.storageisolation.ui

import android.content.Context
import android.graphics.BitmapFactory
import android.media.MediaPlayer
import android.os.Handler
import android.os.HandlerThread
import android.os.ParcelFileDescriptor
import android.os.ProxyFileDescriptorCallback
import android.os.storage.StorageManager
import android.system.ErrnoException
import android.system.Os
import android.system.OsConstants
import android.webkit.MimeTypeMap
import androidx.compose.foundation.Image
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Button
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Slider
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.ImageBitmap
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.unit.dp
import com.yg.storageisolation.ipc.DaemonClient
import java.io.IOException
import java.util.Locale
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.awaitCancellation
import kotlinx.coroutines.delay
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withContext
import yg.storage_isolation.v1.ManagerFileRequest
import yg.storage_isolation.v1.ManagerFiles
import yg.storage_isolation.v1.MsgType

internal fun mediaPreviewType(path: String): String? {
    val mime = MimeTypeMap.getSingleton().getMimeTypeFromExtension(path.substringAfterLast('.', "").lowercase(Locale.ROOT)) ?: return null
    return mime.substringBefore('/').takeIf { it == "image" || it == "audio" }
}

private suspend fun mediaChunk(client: DaemonClient, request: ManagerFileRequest, offset: Long, length: Int): ManagerFiles =
    client.call(MsgType.MSG_MANAGER_FILES, request.toBuilder().setPreview(true).setPreviewOffset(offset).setPreviewLength(length).build()) { ManagerFiles.parseFrom(it.payload) }

// A seekable, read-only proxy streams directly from the scoped daemon API; no public copy or URI grant.
private suspend fun openMedia(context: Context, client: DaemonClient, request: ManagerFileRequest): ParcelFileDescriptor {
    val first = mediaChunk(client, request, 0, 1)
    check(first.hasPreviewSize() && first.previewSize >= 0) { "请更新配套服务后再预览图片或音乐" }
    val size = first.previewSize
    val worker = HandlerThread("yg-media-read").apply { start() }
    try {
        return context.getSystemService(StorageManager::class.java).openProxyFileDescriptor(
            ParcelFileDescriptor.MODE_READ_ONLY,
            object : ProxyFileDescriptorCallback() {
                override fun onGetSize(): Long = size
                override fun onRead(offset: Long, count: Int, data: ByteArray): Int {
                    if (offset < 0 || count < 0 || count > data.size) throw ErrnoException("media read", OsConstants.EINVAL)
                    return try {
                        runBlocking {
                            var copied = 0
                            while (copied < count && offset + copied < size) {
                                val result = mediaChunk(client, request, offset + copied, minOf(65536, count - copied))
                                if (!result.hasPreviewSize() || result.previewSize != size) throw IOException("预览文件已变化")
                                val bytes = result.preview.toByteArray()
                                if (bytes.isEmpty()) break
                                if (bytes.size > count - copied) throw IOException("invalid media read length")
                                bytes.copyInto(data, copied); copied += bytes.size
                            }
                            copied
                        }
                    } catch (_: Exception) { throw ErrnoException("media read", OsConstants.EIO) }
                }
                override fun onRelease() { worker.quitSafely() }
            },
            Handler(worker.looper),
        )
    } catch (error: Exception) { worker.quitSafely(); throw error }
}

@Composable
internal fun MediaPreview(state: ManagerState, request: ManagerFileRequest, close: () -> Unit) {
    val image = mediaPreviewType(request.relativePath) == "image"
    var bitmap by remember { mutableStateOf<ImageBitmap?>(null) }
    var player by remember { mutableStateOf<MediaPlayer?>(null) }
    var prepared by remember { mutableStateOf(false) }
    var playing by remember { mutableStateOf(false) }
    var duration by remember { mutableStateOf(0) }
    var position by remember { mutableStateOf(0) }
    var error by remember { mutableStateOf("") }
    LaunchedEffect(request) {
        var file: ParcelFileDescriptor? = null
        var audio: MediaPlayer? = null
        try {
            withContext(Dispatchers.IO) { file = openMedia(state.context, state.client, request) }
            val descriptor = checkNotNull(file).fileDescriptor
            if (image) {
                bitmap = withContext(Dispatchers.IO) {
                    val options = BitmapFactory.Options().apply { inJustDecodeBounds = true }
                    BitmapFactory.decodeFileDescriptor(descriptor, null, options)
                    check(options.outWidth > 0 && options.outHeight > 0) { "图片格式不受支持或文件已损坏" }
                    options.inJustDecodeBounds = false
                    while (options.outWidth / options.inSampleSize.coerceAtLeast(1) > 2048 || options.outHeight / options.inSampleSize.coerceAtLeast(1) > 2048) options.inSampleSize = options.inSampleSize.coerceAtLeast(1) * 2
                    Os.lseek(descriptor, 0, OsConstants.SEEK_SET)
                    checkNotNull(BitmapFactory.decodeFileDescriptor(descriptor, null, options)) { "图片无法解码" }.asImageBitmap()
                }
            } else {
                audio = MediaPlayer().also { media ->
                    player = media
                    media.setOnPreparedListener { duration = it.duration.coerceAtLeast(0); prepared = true }
                    media.setOnCompletionListener { playing = false; position = duration }
                    media.setOnErrorListener { _, _, _ -> error = "音乐格式不受支持或文件无法读取"; playing = false; true }
                }
                withContext(Dispatchers.IO) { audio?.setDataSource(descriptor); audio?.prepareAsync() }
            }
            awaitCancellation()
        } catch (cancelled: CancellationException) { throw cancelled }
        catch (_: OutOfMemoryError) { error = "图片过大或当前内存不足，无法预览" }
        catch (failure: Exception) { error = failure.message ?: "无法预览此文件" }
        finally { audio?.release(); file?.close(); player = null }
    }
    LaunchedEffect(playing, prepared) {
        while (playing && prepared) { position = runCatching { player?.currentPosition ?: 0 }.getOrDefault(0); delay(500) }
    }
    EditorPage(request.relativePath.substringAfterLast('/'), close, save = close, enabled = true, confirmLabel = "关闭") {
        SectionCard {
            if (error.isNotEmpty()) Info(error, true)
            else if (image) {
                bitmap?.let {
                    Image(
                        it,
                        "图片预览",
                        Modifier.fillMaxWidth().heightIn(min = 240.dp, max = 520.dp).clip(RoundedCornerShape(12.dp)),
                        contentScale = ContentScale.Fit,
                    )
                } ?: Box(Modifier.fillMaxWidth().padding(32.dp), contentAlignment = Alignment.Center) { CircularProgressIndicator() }
            } else {
                Heading("音乐预览", request.relativePath.substringAfterLast('/'))
                if (!prepared) Box(Modifier.fillMaxWidth().padding(20.dp), contentAlignment = Alignment.Center) { CircularProgressIndicator() }
                Slider(
                    value = position.toFloat().coerceAtMost(duration.toFloat()),
                    onValueChange = { position = it.toInt(); player?.seekTo(position) },
                    valueRange = 0f..duration.coerceAtLeast(1).toFloat(),
                    enabled = prepared && error.isEmpty(),
                )
                AppText("${position / 60000}:${(position / 1000 % 60).toString().padStart(2, '0')} / ${duration / 60000}:${(duration / 1000 % 60).toString().padStart(2, '0')}")
                Button(
                    onClick = {
                        runCatching { if (playing) player?.pause() else player?.start(); playing = !playing }
                            .onFailure { error = "播放失败：${it.message}" }
                    },
                    enabled = prepared && error.isEmpty(),
                    modifier = Modifier.fillMaxWidth(),
                ) { AppText(if (playing) "暂停" else "播放") }
            }
            AppText("只读查看，不导出到公共目录；关闭页面即停止预览。", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}
