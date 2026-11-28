// SPDX-License-Identifier: Apache-2.0
package com.yg.storageisolation.ui

import android.os.Build
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.Canvas
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyListScope
import androidx.compose.foundation.lazy.LazyListState
import androidx.compose.foundation.lazy.rememberLazyListState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.dynamicDarkColorScheme
import androidx.compose.material3.dynamicLightColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

@Immutable
internal data class GlassStyle(
    val enabled: Boolean,
    val dark: Boolean,
)

internal val LocalGlassStyle = staticCompositionLocalOf { GlassStyle(enabled = false, dark = false) }

@Immutable
internal data class StatusPalette(
    val successContainer: Color,
    val onSuccessContainer: Color,
    val warningContainer: Color,
    val onWarningContainer: Color,
    val dangerContainer: Color,
    val onDangerContainer: Color,
    val infoContainer: Color,
    val onInfoContainer: Color,
    val cardBorder: Color,
)

private val LightStatusPalette = StatusPalette(
    successContainer = Color(0xFFD6F3E4),
    onSuccessContainer = Color(0xFF0A4732),
    warningContainer = Color(0xFFFFECD1),
    onWarningContainer = Color(0xFF6B3F00),
    dangerContainer = Color(0xFFFFE2E0),
    onDangerContainer = Color(0xFF8C1D18),
    infoContainer = Color(0xFFE7EEFA),
    onInfoContainer = Color(0xFF1F4578),
    cardBorder = Color(0xFFE1E8E4),
)

private val DarkStatusPalette = StatusPalette(
    successContainer = Color(0xFF164A35),
    onSuccessContainer = Color(0xFFAEF0CD),
    warningContainer = Color(0xFF4D3208),
    onWarningContainer = Color(0xFFFFD99B),
    dangerContainer = Color(0xFF5C1E1B),
    onDangerContainer = Color(0xFFFFB8B2),
    infoContainer = Color(0xFF1C3557),
    onInfoContainer = Color(0xFFB7D4FF),
    cardBorder = Color(0xFF28352E),
)

internal val LocalStatusPalette = staticCompositionLocalOf { LightStatusPalette }

private val LightColors = lightColorScheme(
    primary = Color(0xFF146C4E),
    onPrimary = Color.White,
    primaryContainer = Color(0xFFD4F2E2),
    onPrimaryContainer = Color(0xFF0A3826),
    secondary = Color(0xFF3E6352),
    onSecondary = Color.White,
    secondaryContainer = Color(0xFFDCEEE4),
    onSecondaryContainer = Color(0xFF133829),
    tertiary = Color(0xFF2B6282),
    onTertiary = Color.White,
    tertiaryContainer = Color(0xFFD5ECFA),
    onTertiaryContainer = Color(0xFF0F354C),
    error = Color(0xFFBA1A1A),
    onError = Color.White,
    errorContainer = Color(0xFFFFDAD6),
    onErrorContainer = Color(0xFF410002),
    background = Color(0xFFF4F7F5),
    onBackground = Color(0xFF161D19),
    surface = Color(0xFFFFFFFF),
    onSurface = Color(0xFF161D19),
    surfaceVariant = Color(0xFFE6ECE8),
    onSurfaceVariant = Color(0xFF4B5951),
    outline = Color(0xFF77867D),
    outlineVariant = Color(0xFFD7E0DA),
    surfaceContainerLowest = Color(0xFFFFFFFF),
    surfaceContainerLow = Color(0xFFF8FBF9),
    surfaceContainer = Color(0xFFEFF4F1),
    surfaceContainerHigh = Color(0xFFE8EFEA),
    surfaceContainerHighest = Color(0xFFDFEAE3),
    surfaceTint = Color(0xFF146C4E),
)

private val DarkColors = darkColorScheme(
    primary = Color(0xFF88D9B3),
    onPrimary = Color(0xFF003824),
    primaryContainer = Color(0xFF15523A),
    onPrimaryContainer = Color(0xFFC4F5DB),
    secondary = Color(0xFFAFCDBF),
    onSecondary = Color(0xFF1B362A),
    secondaryContainer = Color(0xFF2B4B3C),
    onSecondaryContainer = Color(0xFFDCEEE4),
    tertiary = Color(0xFF9ACBE8),
    onTertiary = Color(0xFF06344B),
    tertiaryContainer = Color(0xFF1F4B65),
    onTertiaryContainer = Color(0xFFD5ECFA),
    error = Color(0xFFFFB4AB),
    onError = Color(0xFF690005),
    errorContainer = Color(0xFF7D1F1A),
    onErrorContainer = Color(0xFFFFDAD6),
    background = Color(0xFF0E1411),
    onBackground = Color(0xFFE2EAE4),
    surface = Color(0xFF151D19),
    onSurface = Color(0xFFE2EAE4),
    surfaceVariant = Color(0xFF26332C),
    onSurfaceVariant = Color(0xFFB5C4BA),
    outline = Color(0xFF7F8E85),
    outlineVariant = Color(0xFF2C3A32),
    surfaceContainerLowest = Color(0xFF101713),
    surfaceContainerLow = Color(0xFF18211C),
    surfaceContainer = Color(0xFF1D2722),
    surfaceContainerHigh = Color(0xFF25322B),
    surfaceContainerHighest = Color(0xFF2E3D35),
    surfaceTint = Color(0xFF88D9B3),
)

private val GlassLightColors = lightColorScheme(
    primary = Color(0xFF0A6E5C),
    onPrimary = Color.White,
    primaryContainer = Color(0xFFC5F4E6),
    onPrimaryContainer = Color(0xFF06382E),
    secondary = Color(0xFF285F7D),
    onSecondary = Color.White,
    secondaryContainer = Color(0xFFD2ECFA),
    onSecondaryContainer = Color(0xFF0E3449),
    tertiary = Color(0xFF4B5C9B),
    onTertiary = Color.White,
    tertiaryContainer = Color(0xFFDCE2FF),
    onTertiaryContainer = Color(0xFF1A2859),
    error = Color(0xFFBA1A1A),
    onError = Color.White,
    errorContainer = Color(0xFFFFDAD6),
    onErrorContainer = Color(0xFF410002),
    background = Color(0xFFEAF4F7),
    onBackground = Color(0xFF0F1D21),
    surface = Color(0xFFF5FAFB),
    onSurface = Color(0xFF0F1D21),
    surfaceVariant = Color(0xFFDCEBF0),
    onSurfaceVariant = Color(0xFF425861),
    outline = Color(0xFF6B848E),
    outlineVariant = Color(0xFFC9DEE6),
    surfaceContainerLowest = Color(0xFFFFFFFF),
    surfaceContainerLow = Color(0xFFF2F9FB),
    surfaceContainer = Color(0xFFEAF4F7),
    surfaceContainerHigh = Color(0xFFE3EFF3),
    surfaceContainerHighest = Color(0xFFD7E7ED),
    surfaceTint = Color(0xFF0A6E5C),
)

private val GlassDarkColors = darkColorScheme(
    primary = Color(0xFF6EE7C8),
    onPrimary = Color(0xFF00382C),
    primaryContainer = Color(0xFF104F42),
    onPrimaryContainer = Color(0xFFC5F8EA),
    secondary = Color(0xFF8CD0F5),
    onSecondary = Color(0xFF09344B),
    secondaryContainer = Color(0xFF194B66),
    onSecondaryContainer = Color(0xFFD2ECFA),
    tertiary = Color(0xFFB6C4FF),
    onTertiary = Color(0xFF1B2B65),
    tertiaryContainer = Color(0xFF2D3E7A),
    onTertiaryContainer = Color(0xFFDCE2FF),
    error = Color(0xFFFFB4AB),
    onError = Color(0xFF690005),
    errorContainer = Color(0xFF7D1F1A),
    onErrorContainer = Color(0xFFFFDAD6),
    background = Color(0xFF071115),
    onBackground = Color(0xFFE5F1F4),
    surface = Color(0xFF112026),
    onSurface = Color(0xFFE5F1F4),
    surfaceVariant = Color(0xFF1F343D),
    onSurfaceVariant = Color(0xFFACC2CA),
    outline = Color(0xFF6F8A94),
    outlineVariant = Color(0xFF2A424C),
    surfaceContainerLowest = Color(0xFF0A161A),
    surfaceContainerLow = Color(0xFF14242B),
    surfaceContainer = Color(0xFF1A2D35),
    surfaceContainerHigh = Color(0xFF213740),
    surfaceContainerHighest = Color(0xFF2A444F),
    surfaceTint = Color(0xFF6EE7C8),
)

private val GlassLightStatusPalette = StatusPalette(
    successContainer = Color(0xB8C7F4E2),
    onSuccessContainer = Color(0xFF064231),
    warningContainer = Color(0xC2FFE9C6),
    onWarningContainer = Color(0xFF693D00),
    dangerContainer = Color(0xC2FFDCD8),
    onDangerContainer = Color(0xFF8C1D18),
    infoContainer = Color(0xB8D8ECFC),
    onInfoContainer = Color(0xFF174372),
    cardBorder = Color(0x9EFFFFFF),
)

private val GlassDarkStatusPalette = StatusPalette(
    successContainer = Color(0x88154F41),
    onSuccessContainer = Color(0xFFB4F7DF),
    warningContainer = Color(0x88523509),
    onWarningContainer = Color(0xFFFFDBA0),
    dangerContainer = Color(0x8861201D),
    onDangerContainer = Color(0xFFFFBBB5),
    infoContainer = Color(0x881B3B5F),
    onInfoContainer = Color(0xFFBCD8FF),
    cardBorder = Color(0x3DFFFFFF),
)

@Composable
internal fun StorageIsolationTheme(
    themeMode: Int,
    dynamicColor: Boolean,
    content: @Composable () -> Unit,
) {
    val liquidGlass = themeMode == 3
    val dark = when (themeMode) {
        1 -> false
        2 -> true
        else -> isSystemInDarkTheme()
    }
    val context = LocalContext.current
    val colors = when {
        liquidGlass && dynamicColor && Build.VERSION.SDK_INT >= 31 ->
            if (dark) dynamicDarkColorScheme(context) else dynamicLightColorScheme(context)
        liquidGlass -> if (dark) GlassDarkColors else GlassLightColors
        dynamicColor && Build.VERSION.SDK_INT >= 31 ->
            if (dark) dynamicDarkColorScheme(context) else dynamicLightColorScheme(context)
        dark -> DarkColors
        else -> LightColors
    }
    val statusPalette = when {
        liquidGlass && dark -> GlassDarkStatusPalette
        liquidGlass -> GlassLightStatusPalette
        dark -> DarkStatusPalette
        else -> LightStatusPalette
    }
    CompositionLocalProvider(
        LocalStatusPalette provides statusPalette,
        LocalGlassStyle provides GlassStyle(enabled = liquidGlass, dark = dark),
    ) {
        MaterialTheme(colorScheme = colors, content = content)
    }
}

@Composable
internal fun LiquidGlassBackdrop(modifier: Modifier = Modifier) {
    val glass = LocalGlassStyle.current
    if (!glass.enabled) {
        Box(modifier.fillMaxSize().background(MaterialTheme.colorScheme.background))
        return
    }
    val primary = MaterialTheme.colorScheme.primary
    val tertiary = MaterialTheme.colorScheme.tertiary
    Canvas(modifier.fillMaxSize()) {
        val w = size.width
        val h = size.height
        val baseGradient = if (glass.dark) {
            listOf(Color(0xFF061015), Color(0xFF0A1722), Color(0xFF081412))
        } else {
            listOf(Color(0xFFE6F4F3), Color(0xFFE5EFFA), Color(0xFFEDF6F0))
        }
        drawRect(Brush.linearGradient(colors = baseGradient, start = Offset.Zero, end = Offset(w, h)))

        val orbAlphaA = if (glass.dark) 0.34f else 0.44f
        val orbAlphaB = if (glass.dark) 0.28f else 0.38f
        val orbAlphaC = if (glass.dark) 0.24f else 0.32f
        val mintGlow = if (glass.dark) Color(0xFF0F766E) else Color(0xFF6EE7D8)
        val skyGlow = if (glass.dark) Color(0xFF1D4ED8) else Color(0xFF7DD3FC)
        val irisGlow = if (glass.dark) Color(0xFF4F46E5) else Color(0xFFC4B5FD)
        val emeraldGlow = if (glass.dark) primary else Color(0xFF86EFAC)

        drawCircle(
            brush = Brush.radialGradient(
                colors = listOf(mintGlow.copy(alpha = orbAlphaA), Color.Transparent),
                center = Offset(w * 0.14f, h * 0.10f),
                radius = w * 0.78f,
            ),
            radius = w * 0.78f,
            center = Offset(w * 0.14f, h * 0.10f),
        )
        drawCircle(
            brush = Brush.radialGradient(
                colors = listOf(skyGlow.copy(alpha = orbAlphaB), Color.Transparent),
                center = Offset(w * 0.92f, h * 0.26f),
                radius = w * 0.72f,
            ),
            radius = w * 0.72f,
            center = Offset(w * 0.92f, h * 0.26f),
        )
        drawCircle(
            brush = Brush.radialGradient(
                colors = listOf(irisGlow.copy(alpha = orbAlphaC), Color.Transparent),
                center = Offset(w * 0.18f, h * 0.64f),
                radius = w * 0.68f,
            ),
            radius = w * 0.68f,
            center = Offset(w * 0.18f, h * 0.64f),
        )
        drawCircle(
            brush = Brush.radialGradient(
                colors = listOf(emeraldGlow.copy(alpha = orbAlphaB * 0.85f), Color.Transparent),
                center = Offset(w * 0.84f, h * 0.86f),
                radius = w * 0.75f,
            ),
            radius = w * 0.75f,
            center = Offset(w * 0.84f, h * 0.86f),
        )
        drawCircle(
            brush = Brush.radialGradient(
                colors = listOf(tertiary.copy(alpha = if (glass.dark) 0.16f else 0.14f), Color.Transparent),
                center = Offset(w * 0.55f, h * 0.45f),
                radius = w * 0.6f,
            ),
            radius = w * 0.6f,
            center = Offset(w * 0.55f, h * 0.45f),
        )
    }
}

internal enum class PillTone { NEUTRAL, SUCCESS, WARNING, DANGER, INFO }

@Composable
internal fun StatusPill(
    text: String,
    tone: PillTone = PillTone.NEUTRAL,
    modifier: Modifier = Modifier,
    leadingDot: Boolean = false,
) {
    val palette = LocalStatusPalette.current
    val glass = LocalGlassStyle.current
    val (bg, fg) = when (tone) {
        PillTone.SUCCESS -> palette.successContainer to palette.onSuccessContainer
        PillTone.WARNING -> palette.warningContainer to palette.onWarningContainer
        PillTone.DANGER -> palette.dangerContainer to palette.onDangerContainer
        PillTone.INFO -> palette.infoContainer to palette.onInfoContainer
        PillTone.NEUTRAL -> MaterialTheme.colorScheme.surfaceContainerHigh to MaterialTheme.colorScheme.onSurfaceVariant
    }
    val pillColor = if (glass.enabled && tone == PillTone.NEUTRAL) {
        if (glass.dark) Color(0x7026404A) else Color(0x99FFFFFF)
    } else bg
    val border = if (glass.enabled) {
        BorderStroke(0.85.dp, if (glass.dark) Color.White.copy(alpha = 0.20f) else Color.White.copy(alpha = 0.88f))
    } else null
    Surface(
        modifier = modifier,
        color = pillColor,
        shape = RoundedCornerShape(999.dp),
        border = border,
    ) {
        Row(
            modifier = Modifier.padding(horizontal = 10.dp, vertical = 4.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            if (leadingDot) {
                Box(Modifier.size(7.dp).clip(CircleShape).background(fg))
            }
            AppText(
                text = text,
                style = MaterialTheme.typography.labelMedium,
                fontWeight = FontWeight.Medium,
                color = fg,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
        }
    }
}

@Composable
internal fun IconBadge(
    icon: String,
    tint: Color = MaterialTheme.colorScheme.primary,
    containerColor: Color = MaterialTheme.colorScheme.primaryContainer,
    size: Dp = 40.dp,
    iconSize: Dp = 21.dp,
) {
    val glass = LocalGlassStyle.current
    val badgeShape = RoundedCornerShape(12.dp)
    val mod = Modifier
        .size(size)
        .clip(badgeShape)
        .background(if (glass.enabled) containerColor.copy(alpha = containerColor.alpha * 0.82f) else containerColor)
        .let {
            if (glass.enabled) {
                it.border(
                    width = 0.9.dp,
                    brush = Brush.linearGradient(
                        listOf(
                            Color.White.copy(alpha = if (glass.dark) 0.28f else 0.88f),
                            tint.copy(alpha = 0.22f),
                        ),
                    ),
                    shape = badgeShape,
                )
            } else it
        }
    Box(
        modifier = mod,
        contentAlignment = Alignment.Center,
    ) {
        Glyph(icon, null, Modifier.size(iconSize), tint)
    }
}

@Composable
internal fun glassSpecularBorder(): BorderStroke {
    val glass = LocalGlassStyle.current
    val primary = MaterialTheme.colorScheme.primary
    return BorderStroke(
        width = 1.2.dp,
        brush = Brush.linearGradient(
            colors = if (glass.dark) {
                listOf(Color.White.copy(alpha = 0.34f), Color.White.copy(alpha = 0.08f), primary.copy(alpha = 0.28f))
            } else {
                listOf(Color.White.copy(alpha = 0.96f), Color.White.copy(alpha = 0.44f), primary.copy(alpha = 0.24f))
            },
        ),
    )
}

@Composable
internal fun SectionCard(
    modifier: Modifier = Modifier,
    containerColor: Color = MaterialTheme.colorScheme.surface,
    contentPadding: PaddingValues = PaddingValues(16.dp),
    onClick: (() -> Unit)? = null,
    enabled: Boolean = true,
    content: @Composable ColumnScope.() -> Unit,
) {
    val palette = LocalStatusPalette.current
    val glass = LocalGlassStyle.current
    val shape = RoundedCornerShape(if (glass.enabled) 22.dp else 18.dp)
    val border = if (glass.enabled) glassSpecularBorder() else BorderStroke(1.dp, palette.cardBorder.copy(alpha = 0.7f))
    val colors = CardDefaults.cardColors(
        containerColor = if (glass.enabled) Color.Transparent else containerColor,
        contentColor = MaterialTheme.colorScheme.onSurface,
    )
    val glassFill = if (glass.enabled) {
        val highlighted = containerColor == MaterialTheme.colorScheme.surfaceContainerLow
        Brush.verticalGradient(
            colors = when {
                glass.dark && highlighted -> listOf(Color(0x9E1C3840), Color(0x70102229))
                glass.dark -> listOf(Color(0x8C192F38), Color(0x61112026))
                highlighted -> listOf(Color(0xD9F4FCFA), Color(0xA6E8F5F8))
                else -> listOf(Color(0xCCFFFFFF), Color(0x91FFFFFF))
            },
        )
    } else null
    val body: @Composable ColumnScope.() -> Unit = {
        val inner: @Composable () -> Unit = {
            Column(
                modifier = Modifier.padding(contentPadding),
                verticalArrangement = Arrangement.spacedBy(10.dp),
                content = content,
            )
        }
        if (glassFill != null) {
            Box(Modifier.fillMaxWidth().background(glassFill)) { inner() }
        } else {
            inner()
        }
    }
    if (onClick != null) {
        Card(
            onClick = onClick,
            enabled = enabled,
            modifier = modifier.fillMaxWidth(),
            shape = shape,
            colors = colors,
            border = border,
            elevation = CardDefaults.cardElevation(defaultElevation = 0.dp),
            content = body,
        )
    } else {
        Card(
            modifier = modifier.fillMaxWidth(),
            shape = shape,
            colors = colors,
            border = border,
            elevation = CardDefaults.cardElevation(defaultElevation = 0.dp),
            content = body,
        )
    }
}

@Composable
internal fun Page(
    horizontalPadding: Dp = 16.dp,
    listState: LazyListState = rememberLazyListState(),
    content: LazyListScope.() -> Unit,
) {
    LazyColumn(
        state = listState,
        modifier = Modifier.widthIn(max = 860.dp).fillMaxSize(),
        contentPadding = PaddingValues(horizontal = horizontalPadding, vertical = 12.dp),
        verticalArrangement = Arrangement.spacedBy(12.dp),
        content = content,
    )
}

@Composable
internal fun Panel(
    modifier: Modifier = Modifier,
    content: @Composable () -> Unit,
) {
    SectionCard(modifier = modifier) { content() }
}

@Composable
internal fun Heading(title: String, subtitle: String? = null) {
    Column(verticalArrangement = Arrangement.spacedBy(3.dp)) {
        AppText(
            title,
            style = MaterialTheme.typography.titleMedium,
            fontWeight = FontWeight.SemiBold,
            maxLines = 2,
            overflow = TextOverflow.Ellipsis,
        )
        if (!subtitle.isNullOrEmpty()) {
            AppText(
                subtitle,
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
            )
        }
    }
}

@Composable
internal fun Badge(text: String, positive: Boolean = false) {
    StatusPill(text, if (positive) PillTone.SUCCESS else PillTone.NEUTRAL)
}

@Composable
internal fun Info(text: String, warning: Boolean = false) {
    val palette = LocalStatusPalette.current
    val bg = if (warning) palette.dangerContainer else MaterialTheme.colorScheme.surfaceContainerLow
    val fg = if (warning) palette.onDangerContainer else MaterialTheme.colorScheme.onSurfaceVariant
    val icon = if (warning) "warning" else "info"
    Surface(
        modifier = Modifier.fillMaxWidth(),
        color = bg,
        shape = RoundedCornerShape(14.dp),
        border = BorderStroke(1.dp, if (warning) fg.copy(alpha = 0.25f) else palette.cardBorder),
    ) {
        Row(
            modifier = Modifier.padding(12.dp),
            verticalAlignment = Alignment.Top,
            horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            Glyph(icon, null, Modifier.padding(top = 1.dp).size(18.dp), fg)
            AppText(text, Modifier.weight(1f), style = MaterialTheme.typography.bodySmall, color = fg)
        }
    }
}

@Composable
internal fun EmptyState(
    title: String,
    body: String,
    icon: String = "files",
    action: (@Composable () -> Unit)? = null,
) {
    SectionCard {
        Column(
            modifier = Modifier.fillMaxWidth().padding(vertical = 18.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
            verticalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            IconBadge(
                icon = icon,
                tint = MaterialTheme.colorScheme.primary,
                containerColor = MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.65f),
                size = 52.dp,
                iconSize = 26.dp,
            )
            AppText(
                title,
                style = MaterialTheme.typography.titleMedium,
                fontWeight = FontWeight.SemiBold,
                textAlign = TextAlign.Center,
            )
            AppText(
                body,
                style = MaterialTheme.typography.bodySmall,
                color = MaterialTheme.colorScheme.onSurfaceVariant,
                textAlign = TextAlign.Center,
            )
            if (action != null) {
                Spacer(Modifier.size(2.dp))
                action()
            }
        }
    }
}

@Composable
internal fun SettingsNavRow(
    icon: String,
    title: String,
    subtitle: String,
    tint: Color = MaterialTheme.colorScheme.primary,
    badge: String? = null,
    badgeTone: PillTone = PillTone.NEUTRAL,
    onClick: () -> Unit,
) {
    Surface(
        onClick = onClick,
        color = Color.Transparent,
        shape = RoundedCornerShape(12.dp),
    ) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(horizontal = 4.dp, vertical = 10.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            IconBadge(icon, tint = tint, containerColor = tint.copy(alpha = 0.12f), size = 38.dp, iconSize = 20.dp)
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                AppText(title, style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.Medium)
                AppText(subtitle, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant, maxLines = 2, overflow = TextOverflow.Ellipsis)
            }
            if (!badge.isNullOrEmpty()) {
                StatusPill(badge, badgeTone)
            }
            Glyph("forward", null, Modifier.size(18.dp), MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}

@Composable
internal fun MetricBlock(
    label: String,
    value: String,
    modifier: Modifier = Modifier,
    highlight: Boolean = false,
) {
    val glass = LocalGlassStyle.current
    val shape = RoundedCornerShape(if (glass.enabled) 16.dp else 14.dp)
    val blockModifier = if (glass.enabled) {
        val fill = Brush.verticalGradient(
            colors = when {
                glass.dark && highlight -> listOf(Color(0x99165747), Color(0x66103C32))
                glass.dark -> listOf(Color(0x70203740), Color(0x4D15252C))
                highlight -> listOf(Color(0xCCC0F2E1), Color(0x99DAF8EE))
                else -> listOf(Color(0xC2FFFFFF), Color(0x82FFFFFF))
            },
        )
        val borderColor = if (glass.dark) Color.White.copy(alpha = 0.22f) else Color.White.copy(alpha = 0.90f)
        modifier
            .clip(shape)
            .background(fill)
            .border(1.dp, borderColor, shape)
            .padding(horizontal = 12.dp, vertical = 10.dp)
    } else {
        modifier
            .clip(shape)
            .background(
                if (highlight) MaterialTheme.colorScheme.primaryContainer.copy(alpha = 0.45f)
                else MaterialTheme.colorScheme.surfaceContainerLow
            )
            .padding(horizontal = 12.dp, vertical = 10.dp)
    }
    Column(
        modifier = blockModifier,
        verticalArrangement = Arrangement.spacedBy(3.dp),
    ) {
        AppText(
            value,
            fontSize = 22.sp,
            fontWeight = FontWeight.Bold,
            color = if (highlight) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.onSurface,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
        AppText(
            label,
            style = MaterialTheme.typography.labelSmall,
            color = MaterialTheme.colorScheme.onSurfaceVariant,
            maxLines = 2,
            overflow = TextOverflow.Ellipsis,
        )
    }
}
