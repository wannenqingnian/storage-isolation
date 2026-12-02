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
        Box(Modifier.fillMaxSize()) {
            LiquidGlassBackdrop()
            Surface(
                Modifier.fillMaxSize(),
                color = if (glass.enabled) Color.Transparent else MaterialTheme.colorScheme.background,
            ) {
                Column(Modifier.fillMaxSize()) {
                    val topBarModifier = if (glass.enabled) {
                        Modifier.fillMaxWidth().background(glassTopBarBrush())
                    } else {
                        Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.surface)
                    }
                    Box(topBarModifier) {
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
                    }
                    HorizontalDivider(
                        color = if (glass.enabled) {
                            Color.White.copy(alpha = if (glass.dark) 0.14f else 0.55f)
                        } else {
                            LocalStatusPalette.current.cardBorder.copy(alpha = 0.7f)
                        },
                    )
                    Column(
                        Modifier
                            .weight(1f)
                            .verticalScroll(rememberScrollState())
                            .navigationBarsPadding()
                            .imePadding()
                            .padding(horizontal = 16.dp, vertical = 16.dp),
                        verticalArrangement = Arrangement.spacedBy(14.dp),
                        content = content,
                    )
                }
            }
        }
    }
}
