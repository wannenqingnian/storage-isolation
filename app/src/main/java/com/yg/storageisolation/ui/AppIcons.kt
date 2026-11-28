// SPDX-License-Identifier: Apache-2.0
package com.yg.storageisolation.ui

import androidx.compose.foundation.layout.size
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.PathFillType
import androidx.compose.ui.graphics.SolidColor
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.graphics.vector.PathParser
import androidx.compose.ui.unit.dp

@Composable
internal fun Glyph(
    name: String,
    description: String?,
    modifier: Modifier = Modifier.size(24.dp),
    tint: Color = MaterialTheme.colorScheme.onSurface,
) {
    val data = when (name) {
        "overview", "home" ->
            "M12 3 3 10v10h6v-6h6v6h6V10z"
        "apps" ->
            "M4 4h7v7H4zm9 0h7v7h-7zM4 13h7v7H4zm9 4a3.5 3.5 0 1 0 7 0 3.5 3.5 0 1 0-7 0z"
        "monitor" ->
            "M3 4h18a1 1 0 0 1 1 1v12a1 1 0 0 1-1 1h-7v2h3v2H7v-2h3v-2H3a1 1 0 0 1-1-1V5a1 1 0 0 1 1-1zm1 2v10h16V6H4zm2 5h3l2-3.5L13.5 14l2-3H18v2h-1.4l-3.1 4.6L11 11.2 9.9 13H6z"
        "settings" ->
            "M19.14 12.94c.04-.31.06-.63.06-.94s-.02-.63-.06-.94l2.03-1.58a.5.5 0 0 0 .12-.64l-1.92-3.32a.5.5 0 0 0-.61-.22l-2.39.96a7.14 7.14 0 0 0-1.63-.94l-.36-2.54A.49.49 0 0 0 13.88 2h-3.76a.49.49 0 0 0-.49.42l-.36 2.54c-.59.24-1.13.56-1.63.94l-2.39-.96a.5.5 0 0 0-.61.22L2.72 8.48a.5.5 0 0 0 .12.64l2.03 1.58c-.04.31-.06.63-.06.94s.02.63.06.94l-2.03 1.58a.5.5 0 0 0-.12.64l1.92 3.32c.12.22.39.31.61.22l2.39-.96c.5.38 1.04.7 1.63.94l.36 2.54c.04.24.25.42.49.42h3.76c.24 0 .45-.18.49-.42l.36-2.54c.59-.24 1.13-.56 1.63-.94l2.39.96c.22.09.49 0 .61-.22l1.92-3.32a.5.5 0 0 0-.12-.64l-2.03-1.58zM12 15.5a3.5 3.5 0 1 1 0-7 3.5 3.5 0 0 1 0 7z"
        "shield" ->
            "M12 2 4 5.5v5.9c0 5.1 3.4 9.7 8 11.1 4.6-1.4 8-6 8-11.1V5.5L12 2zm-1.1 13.7L7.3 12l1.4-1.4 2.2 2.2 4.8-4.8 1.4 1.4-6.2 6.3z"
        "shield_off" ->
            "M12 2 4 5.5v5.9c0 5.1 3.4 9.7 8 11.1 4.6-1.4 8-6 8-11.1V5.5L12 2zm3.5 12.1-1.4 1.4L12 13.4l-2.1 2.1-1.4-1.4L10.6 12 8.5 9.9l1.4-1.4L12 10.6l2.1-2.1 1.4 1.4L13.4 12l2.1 2.1z"
        "export" ->
            "M12 3 7 8h3v7h4V8h3l-5-5zm-7 14v2h14v-2H5zm0 2h14v2H5v-2z"
        "space" ->
            "M12 2a10 10 0 1 0 10 10h-2a8 8 0 1 1-8-8V2zm2 0v8h8a8 8 0 0 0-8-8z"
        "back" ->
            "M19 11H7.8l4.9-4.9-1.4-1.4L4 12l7.3 7.3 1.4-1.4L7.8 13H19v-2z"
        "forward" ->
            "M9.3 6.3 15 12l-5.7 5.7-1.4-1.4L12.2 12 7.9 7.7z"
        "search" ->
            "M10.5 3a7.5 7.5 0 1 0 4.6 13.4l4.7 4.7 1.4-1.4-4.7-4.7A7.5 7.5 0 0 0 10.5 3zm0 2a5.5 5.5 0 1 1 0 11 5.5 5.5 0 0 1 0-11z"
        "refresh" ->
            "M17.65 6.35A7.95 7.95 0 0 0 12 4a8 8 0 1 0 7.75 10h-2.1A6 6 0 1 1 16.24 7.76L13 11h7V4l-2.35 2.35z"
        "more" ->
            "M12 5a1.8 1.8 0 1 0 0 3.6A1.8 1.8 0 0 0 12 5zm0 5.2a1.8 1.8 0 1 0 0 3.6 1.8 1.8 0 0 0 0-3.6zm0 5.2a1.8 1.8 0 1 0 0 3.6 1.8 1.8 0 0 0 0-3.6z"
        "document", "rule" ->
            "M6 2h8l5 5v13a2 2 0 0 1-2 2H6a2 2 0 0 1-2-2V4a2 2 0 0 1 2-2zm7 1.8V8h4.2L13 3.8zM8 12v2h8v-2H8zm0 4v2h6v-2H8z"
        "image" ->
            "M4 4h16a2 2 0 0 1 2 2v12a2 2 0 0 1-2 2H4a2 2 0 0 1-2-2V6a2 2 0 0 1 2-2zm4.5 4.5a2 2 0 1 0 0 4 2 2 0 0 0 0-4zM5 17h14l-4.5-6-3.5 4.5-2.5-3L5 17z"
        "audio" ->
            "M12 3v10.6a4 4 0 1 0 2 3.4V7h5V3h-7z"
        "link" ->
            "M10.6 13.4a1 1 0 0 1 0-1.4l2.8-2.8a1 1 0 0 1 1.4 1.4l-2.8 2.8a1 1 0 0 1-1.4 0zm-2.8 5.7a4 4 0 0 1 0-5.7l2.1-2.1 1.4 1.4-2.1 2.1a2 2 0 0 0 2.8 2.8l2.1-2.1 1.4 1.4-2.1 2.1a4 4 0 0 1-5.6 0zm5.6-14.2 2.1-2.1a4 4 0 0 1 5.7 5.7l-2.1 2.1-1.4-1.4 2.1-2.1a2 2 0 1 0-2.8-2.8l-2.1 2.1-1.5-1.5z"
        "share" ->
            "M18 16a3 3 0 0 0-2.4 1.2l-6.7-3.9a3 3 0 0 0 0-2.6l6.7-3.9A3 3 0 1 0 15 5c0 .3.04.6.11.88L8.4 9.8a3 3 0 1 0 0 4.4l6.71 3.92c-.07.28-.11.58-.11.88a3 3 0 1 0 3-3z"
        "template" ->
            "M4 4h16v4H4V4zm0 6h7v10H4V10zm9 0h7v4h-7v-4zm0 6h7v4h-7v-4z"
        "tune" ->
            "M3 7h8v2H3V7zm12 0h6v2h-6V7zm-4-2h2v6h-2V5zM3 15h4v2H3v-2zm8 0h10v2H11v-2zm-4-2h2v6H7v-6z"
        "backup" ->
            "M12 2a9 9 0 0 0-8.6 6.4l1.9.6A7 7 0 1 1 12 19a7 7 0 0 1-6.5-4.4l-1.9.7A9 9 0 1 0 12 2zm-1 5v6l4.7 2.8 1-1.6-3.7-2.2V7h-2z"
        "boot" ->
            "M13 3h-2v10h2V3zm4.8 2.2-1.4 1.4A7 7 0 1 1 7.6 6.6L6.2 5.2a9 9 0 1 0 11.6 0z"
        "auto_app" ->
            "M12 2l2.2 4.8L19 9l-4.8 2.2L12 16l-2.2-4.8L5 9l4.8-2.2L12 2zm6 12 1.2 2.8L22 18l-2.8 1.2L18 22l-1.2-2.8L14 18l2.8-1.2L18 14z"
        "bug" ->
            "M14 4h-4l-1 2H6v2h1v3H5v2h2v2a5 5 0 0 0 10 0v-2h2v-2h-2V8h1V6h-3l-1-2zm-3 8h2v4h-2v-4z"
        "warning" ->
            "M12 3 2 20h20L12 3zm-1 7h2v5h-2v-5zm0 6.5h2v2h-2v-2z"
        "info" ->
            "M12 2a10 10 0 1 0 0 20 10 10 0 0 0 0-20zm-1 8h2v7h-2v-7zm0-3h2v2h-2V7z"
        "filter" ->
            "M4 5h16v2l-6 6v6l-4-2v-4L4 7V5z"
        "add" ->
            "M11 5h2v6h6v2h-6v6h-2v-6H5v-2h6V5z"
        "close" ->
            "M18.3 5.7 12 12l6.3 6.3-1.4 1.4L10.6 13.4 4.3 19.7 2.9 18.3 9.2 12 2.9 5.7 4.3 4.3l6.3 6.3 6.3-6.3z"
        "check" ->
            "M9.2 16.6 4.5 12l1.4-1.4 3.3 3.2 8.9-8.8L19.5 6.4z"
        "delete" ->
            "M7 4h10l1 2h3v2H3V6h3l1-2zm-1 5h12l-1 11H7L6 9z"
        "copy" ->
            "M8 3h11v13h-2V5H8V3zm-4 4h11v14H4V7zm2 2v10h7V9H6z"
        "move" ->
            "M14 4h6v6h-2V7.4l-5.3 5.3-1.4-1.4L16.6 6H14V4zM4 8h6v2H6v8h8v-4h2v6H4V8z"
        "play" ->
            "M8 5v14l11-7z"
        "pause" ->
            "M7 5h4v14H7zm6 0h4v14h-4z"
        "open_external" ->
            "M14 4h6v6h-2V7.4l-6.3 6.3-1.4-1.4L16.6 6H14V4zM5 5h6v2H7v10h10v-4h2v6H5V5z"
        "arrow_up" ->
            "M11 19V7.8l-4.6 4.6L5 11l7-7 7 7-1.4 1.4-4.6-4.6V19h-2z"
        else ->
            "M3 5h7l2 2h9v12H3V5zm2 4v8h14V9H5z"
    }
    val vector = remember(name) {
        ImageVector.Builder(name, 24.dp, 24.dp, 24f, 24f)
            .addPath(
                PathParser().parsePathString(data).toNodes(),
                fill = SolidColor(Color.Black),
                pathFillType = PathFillType.EvenOdd,
            ).build()
    }
    Icon(vector, description, modifier, tint)
}
