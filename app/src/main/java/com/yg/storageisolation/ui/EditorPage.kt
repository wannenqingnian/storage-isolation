// SPDX-License-Identifier: Apache-2.0
package com.yg.storageisolation.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties

@Composable
internal fun EditorPage(
    title: String,
    close: () -> Unit,
    save: () -> Unit,
    enabled: Boolean,
    confirmLabel: String = "保存",
    content: @Composable ColumnScope.() -> Unit,
) {
    val glass = LocalGlassStyle.current
    Dialog(
        onDismissRequest = close,
        properties = DialogProperties(usePlatformDefaultWidth = false, decorFitsSystemWindows = false),
    ) {
        SyncSystemBarsEffect(dark = glass.dark)
        val backdrop = rememberGlassBackdrop()
        CompositionLocalProvider(LocalGlassBackdrop provides if (glass.enabled) backdrop else null) {
            Box(Modifier.fillMaxSize()) {
                Box(Modifier.fillMaxSize().glassBackdropSource(backdrop, glass.enabled)) {
                    LiquidGlassBackdrop()
                    Surface(
                        Modifier.fillMaxSize(),
                        color = if (glass.enabled) Color.Transparent else MaterialTheme.colorScheme.background,
                    ) {
                        Column(
                            Modifier
                                .fillMaxSize()
                                .verticalScroll(rememberScrollState())
                                .statusBarsPadding()
                                .navigationBarsPadding()
                                .imePadding()
                                .padding(start = 16.dp, top = 80.dp, end = 16.dp, bottom = 16.dp),
                            verticalArrangement = Arrangement.spacedBy(14.dp),
                            content = content,
                        )
                    }
                }
                val topBarModifier = if (glass.enabled) {
                    Modifier
                        .align(Alignment.TopCenter)
                        .fillMaxWidth()
                        .liquidGlassSurface(
                            shape = RoundedCornerShape(bottomStart = 24.dp, bottomEnd = 24.dp),
                            blurRadius = 16.dp,
                            refractionHeight = 14.dp,
                            refractionAmount = 16.dp,
                            chromaticAberration = true,
                            tintAlpha = if (glass.dark) 0.24f else 0.30f,
                            elevation = 8.dp,
                        )
                } else {
                    Modifier
                        .align(Alignment.TopCenter)
                        .fillMaxWidth()
                        .background(MaterialTheme.colorScheme.surface)
                }
                Column(topBarModifier) {
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .statusBarsPadding()
                            .heightIn(min = 64.dp)
                            .padding(horizontal = 8.dp, vertical = 8.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.spacedBy(4.dp),
                    ) {
                        IconButton(onClick = close) { Glyph("close", "取消") }
                        AppText(
                            title,
                            Modifier.weight(1f),
                            style = MaterialTheme.typography.titleMedium,
                            fontWeight = FontWeight.SemiBold,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                        Button(
                            onClick = save,
                            enabled = enabled,
                            shape = RoundedCornerShape(999.dp),
                            modifier = Modifier.padding(end = 6.dp),
                        ) {
                            AppText(confirmLabel)
                        }
                    }
                    if (!glass.enabled) {
                        HorizontalDivider(color = LocalStatusPalette.current.cardBorder.copy(alpha = 0.7f))
                    }
                }
            }
        }
    }
}
