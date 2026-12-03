// SPDX-License-Identifier: Apache-2.0
package com.yg.storageisolation.ui

import android.graphics.ColorMatrix
import android.graphics.ColorMatrixColorFilter
import android.graphics.RenderEffect as AndroidRenderEffect
import android.graphics.RuntimeShader
import android.graphics.Shader
import android.os.Build
import androidx.annotation.RequiresApi
import androidx.compose.animation.core.Spring
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.spring
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsPressedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.offset
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.CornerBasedShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.Stable
import androidx.compose.runtime.compositionLocalOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.composed
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.draw.drawWithContent
import androidx.compose.ui.draw.shadow
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.Shape
import androidx.compose.ui.graphics.asComposeRenderEffect
import androidx.compose.ui.graphics.drawscope.clipPath
import androidx.compose.ui.graphics.drawscope.withTransform
import androidx.compose.ui.graphics.graphicsLayer
import androidx.compose.ui.graphics.layer.GraphicsLayer
import androidx.compose.ui.graphics.layer.drawLayer
import androidx.compose.ui.graphics.rememberGraphicsLayer
import androidx.compose.ui.layout.onGloballyPositioned
import androidx.compose.ui.layout.positionInRoot
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.platform.LocalLayoutDirection
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.selected
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.IntOffset
import androidx.compose.ui.unit.dp
import kotlin.math.min
import kotlin.math.roundToInt

/**
 * Holds a live GraphicsLayer snapshot of the underlying page content so floating
 * Liquid Glass surfaces (top bar, floating dock, overlays) can apply real-time
 * vibrancy, Gaussian blur, and AGSL lens refraction to whatever scrolls behind them.
 */
@Stable
internal class GlassBackdropState(val layer: GraphicsLayer) {
    var rootOffset by mutableStateOf(Offset.Zero)
}

internal val LocalGlassBackdrop = compositionLocalOf<GlassBackdropState?> { null }

@Composable
internal fun rememberGlassBackdrop(): GlassBackdropState {
    val layer = rememberGraphicsLayer()
    return remember(layer) { GlassBackdropState(layer) }
}

/**
 * Records the decorated composable into [backdrop] without interrupting normal drawing.
 */
internal fun Modifier.glassBackdropSource(
    backdrop: GlassBackdropState?,
    enabled: Boolean,
): Modifier {
    if (!enabled || backdrop == null || Build.VERSION.SDK_INT < Build.VERSION_CODES.S) return this
    return this
        .onGloballyPositioned { coords ->
            backdrop.rootOffset = coords.positionInRoot()
        }
        .drawWithContent {
            backdrop.layer.record {
                this@drawWithContent.drawContent()
            }
            drawLayer(backdrop.layer)
        }
}

// AGSL rounded-rectangle SDF lens refraction with subtle chromatic dispersion and depth rim.
private const val LIQUID_GLASS_LENS_AGSL = """
uniform shader content;
uniform float2 size;
uniform float4 cornerRadii;
uniform float refractionHeight;
uniform float refractionAmount;
uniform float chromaticAberration;

float sdRoundedBox(float2 p, float2 b, float4 r) {
    r.xy = (p.x > 0.0) ? r.xy : r.zw;
    r.x  = (p.y > 0.0) ? r.x  : r.y;
    float2 q = abs(p) - b + r.x;
    return min(max(q.x, q.y), 0.0) + length(max(q, 0.0)) - r.x;
}

float2 sdGradient(float2 p, float2 b, float4 r) {
    const float eps = 1.0;
    float dx = sdRoundedBox(p + float2(eps, 0.0), b, r) - sdRoundedBox(p - float2(eps, 0.0), b, r);
    float dy = sdRoundedBox(p + float2(0.0, eps), b, r) - sdRoundedBox(p - float2(0.0, eps), b, r);
    float2 g = float2(dx, dy);
    float len = length(g);
    return (len > 0.0001) ? (g / len) : float2(0.0);
}

half4 main(float2 coord) {
    float2 halfSize = size * 0.5;
    float2 p = coord - halfSize;
    // AGSL r = (bottomRight, topRight, bottomLeft, topLeft)
    float d = sdRoundedBox(p, halfSize, cornerRadii);
    if (d >= 0.0) {
        return content.eval(coord);
    }
    float distInside = -d;
    if (distInside >= refractionHeight || refractionHeight <= 0.5) {
        return content.eval(coord);
    }
    // Smooth spherical-like rim curvature near the glass edge.
    float t = clamp(1.0 - distInside / refractionHeight, 0.0, 1.0);
    float curve = t * t * (3.0 - 2.0 * t);
    float2 normal = sdGradient(p, halfSize, cornerRadii);
    float2 offset = normal * (curve * refractionAmount);

    if (chromaticAberration > 0.5) {
        float2 disp = offset * 0.14;
        half r = content.eval(clamp(coord - offset - disp, float2(0.0), size)).r;
        half g = content.eval(clamp(coord - offset,        float2(0.0), size)).g;
        half b = content.eval(clamp(coord - offset + disp, float2(0.0), size)).b;
        half a = content.eval(clamp(coord - offset,        float2(0.0), size)).a;
        half rimGlow = half(curve * 0.06);
        return half4(clamp(r + rimGlow, 0.0, 1.0), clamp(g + rimGlow, 0.0, 1.0), clamp(b + rimGlow, 0.0, 1.0), a);
    }
    half4 color = content.eval(clamp(coord - offset, float2(0.0), size));
    half rimGlow = half(curve * 0.05);
    return half4(clamp(color.rgb + rimGlow, 0.0, 1.0), color.a);
}
"""

@RequiresApi(Build.VERSION_CODES.S)
private fun buildBackdropRenderEffect(
    blurPx: Float,
    size: Size,
    cornerRadii: FloatArray?,
    refractionHeightPx: Float,
    refractionAmountPx: Float,
    chromaticAberration: Boolean,
): AndroidRenderEffect {
    // 1. Vibrancy boost (saturation 1.32x + slight lift) so refracted glass looks luminous, not muddy.
    val vibrancyMatrix = ColorMatrix().apply { setSaturation(1.32f) }
    val vibrancy = AndroidRenderEffect.createColorFilterEffect(ColorMatrixColorFilter(vibrancyMatrix))
    val blurred = if (blurPx > 0.5f) {
        AndroidRenderEffect.createBlurEffect(blurPx, blurPx, vibrancy, Shader.TileMode.CLAMP)
    } else {
        vibrancy
    }
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
        cornerRadii != null &&
        size.width > 4f &&
        size.height > 4f &&
        refractionHeightPx > 1f &&
        refractionAmountPx > 1f
    ) {
        return runCatching {
            val shader = RuntimeShader(LIQUID_GLASS_LENS_AGSL).apply {
                setFloatUniform("size", size.width, size.height)
                // Order for sdRoundedBox: (bottomRight, topRight, bottomLeft, topLeft)
                setFloatUniform(
                    "cornerRadii",
                    cornerRadii[2],
                    cornerRadii[1],
                    cornerRadii[3],
                    cornerRadii[0],
                )
                setFloatUniform("refractionHeight", refractionHeightPx)
                setFloatUniform("refractionAmount", refractionAmountPx)
                setFloatUniform("chromaticAberration", if (chromaticAberration) 1f else 0f)
            }
            AndroidRenderEffect.createChainEffect(
                AndroidRenderEffect.createRuntimeShaderEffect(shader, "content"),
                blurred,
            )
        }.getOrDefault(blurred)
    }
    return blurred
}

/**
 * Applies real-time Liquid Glass optics (captured backdrop + vibrancy + Gaussian blur +
 * AGSL edge lens refraction + thin luminous tint + specular rim highlight) when Liquid Glass
 * is active and a [LocalGlassBackdrop] is available.
 */
internal fun Modifier.liquidGlassSurface(
    shape: Shape,
    blurRadius: Dp = 14.dp,
    refractionHeight: Dp = 18.dp,
    refractionAmount: Dp = 20.dp,
    chromaticAberration: Boolean = true,
    tintAlpha: Float? = null,
    elevation: Dp = 10.dp,
    showBorder: Boolean = true,
): Modifier = composed {
    val glass = LocalGlassStyle.current
    val backdrop = LocalGlassBackdrop.current
    val scheme = MaterialTheme.colorScheme
    if (!glass.enabled) return@composed this

    val density = LocalDensity.current
    val layoutDirection = LocalLayoutDirection.current
    var boxOffset by remember { mutableStateOf(Offset.Zero) }
    var boxSize by remember { mutableStateOf(Size.Zero) }

    val blurPx = with(density) { blurRadius.toPx() }
    val effTintAlpha = tintAlpha ?: if (glass.dark) 0.28f else 0.34f
    val tintColor = if (glass.dark) {
        scheme.surfaceContainerHigh.copy(alpha = effTintAlpha)
    } else {
        Color.White.copy(alpha = effTintAlpha)
    }
    val accentVeil = scheme.primary.copy(alpha = if (glass.dark) 0.06f else 0.04f)
    val rimBrush = Brush.linearGradient(
        colors = if (glass.dark) {
            listOf(
                Color.White.copy(alpha = 0.42f),
                Color.White.copy(alpha = 0.08f),
                scheme.primary.copy(alpha = 0.36f),
            )
        } else {
            listOf(
                Color.White.copy(alpha = 0.96f),
                Color.White.copy(alpha = 0.42f),
                scheme.primary.copy(alpha = 0.28f),
            )
        },
    )

    val canRealTimeGlass = backdrop != null && Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
    val cornerRadii = remember(shape, boxSize, density, layoutDirection) {
        if (shape is CornerBasedShape && boxSize.width > 0f && boxSize.height > 0f) {
            val maxR = boxSize.minDimension * 0.5f
            val tl = shape.topStart.toPx(boxSize, density).coerceAtMost(maxR)
            val tr = shape.topEnd.toPx(boxSize, density).coerceAtMost(maxR)
            val br = shape.bottomEnd.toPx(boxSize, density).coerceAtMost(maxR)
            val bl = shape.bottomStart.toPx(boxSize, density).coerceAtMost(maxR)
            floatArrayOf(tl, tr, br, bl)
        } else {
            null
        }
    }

    val renderEffect = remember(
        canRealTimeGlass,
        blurPx,
        boxSize,
        cornerRadii,
        refractionHeight,
        refractionAmount,
        chromaticAberration,
    ) {
        if (!canRealTimeGlass || boxSize.width <= 0f || boxSize.height <= 0f) {
            null
        } else if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            val minDim = boxSize.minDimension
            val rhPx = with(density) { min(refractionHeight.toPx(), minDim * 0.36f) }
            val raPx = with(density) { min(refractionAmount.toPx(), minDim * 0.42f) }
            buildBackdropRenderEffect(
                blurPx = blurPx,
                size = boxSize,
                cornerRadii = cornerRadii,
                refractionHeightPx = rhPx,
                refractionAmountPx = raPx,
                chromaticAberration = chromaticAberration,
            ).asComposeRenderEffect()
        } else {
            null
        }
    }

    val backdropLayer = if (canRealTimeGlass) rememberGraphicsLayer() else null

    this
        .shadow(
            elevation = elevation,
            shape = shape,
            ambientColor = Color.Black.copy(alpha = if (glass.dark) 0.36f else 0.14f),
            spotColor = scheme.primary.copy(alpha = if (glass.dark) 0.28f else 0.16f),
        )
        .onGloballyPositioned { coords ->
            boxOffset = coords.positionInRoot()
            boxSize = Size(coords.size.width.toFloat(), coords.size.height.toFloat())
        }
        .clip(shape)
        .drawBehind {
            if (backdrop != null && backdropLayer != null && renderEffect != null) {
                val dx = backdrop.rootOffset.x - boxOffset.x
                val dy = backdrop.rootOffset.y - boxOffset.y
                backdropLayer.renderEffect = renderEffect
                backdropLayer.record {
                    withTransform({ translate(left = dx, top = dy) }) {
                        drawLayer(backdrop.layer)
                    }
                }
                val outline = shape.createOutline(size, layoutDirection, this)
                if (outline is androidx.compose.ui.graphics.Outline.Generic) {
                    clipPath(outline.path) { drawLayer(backdropLayer) }
                } else {
                    drawLayer(backdropLayer)
                }
            }
            // Thin glass body tint + subtle accent optical veil + top specular sheen.
            drawRect(tintColor)
            drawRect(accentVeil)
            drawRect(
                Brush.verticalGradient(
                    colors = listOf(
                        Color.White.copy(alpha = if (glass.dark) 0.14f else 0.34f),
                        Color.Transparent,
                        Color.Black.copy(alpha = if (glass.dark) 0.12f else 0.03f),
                    ),
                ),
            )
        }
        .let { mod ->
            if (showBorder) mod.border(width = 1.dp, brush = rimBrush, shape = shape) else mod
        }
}

/**
 * Floating iOS-style Liquid Glass capsule bottom bar with spring-animated sliding lens pill
 * and real-time refraction of scrolling content underneath.
 */
@Composable
internal fun LiquidGlassFloatingDock(
    tabs: List<Pair<String, String>>,
    selectedKey: String,
    onSelect: (String) -> Unit,
    modifier: Modifier = Modifier,
) {
    val glass = LocalGlassStyle.current
    val scheme = MaterialTheme.colorScheme
    val selectedIndex = tabs.indexOfFirst { it.first == selectedKey }.coerceAtLeast(0)
    val animatedIndex by animateFloatAsState(
        targetValue = selectedIndex.toFloat(),
        animationSpec = spring(
            dampingRatio = 0.68f,
            stiffness = Spring.StiffnessMediumLow,
        ),
        label = "dock-pill",
    )
    val dockShape = RoundedCornerShape(32.dp)

    Box(
        modifier = modifier
            .fillMaxWidth()
            .navigationBarsPadding()
            .padding(horizontal = 18.dp, vertical = 10.dp),
        contentAlignment = Alignment.Center,
    ) {
        BoxWithConstraints(
            modifier = Modifier
                .fillMaxWidth()
                .height(64.dp)
                .liquidGlassSurface(
                    shape = dockShape,
                    blurRadius = 18.dp,
                    refractionHeight = 22.dp,
                    refractionAmount = 26.dp,
                    chromaticAberration = true,
                    tintAlpha = if (glass.dark) 0.24f else 0.30f,
                    elevation = 14.dp,
                )
                .padding(horizontal = 6.dp, vertical = 5.dp),
        ) {
            val count = tabs.size.coerceAtLeast(1)
            val tabWidth = maxWidth / count
            val pillOffsetPx = with(LocalDensity.current) { (tabWidth * animatedIndex).toPx().roundToInt() }

            // Spring-animated luminous liquid pill behind the active tab.
            Box(
                modifier = Modifier
                    .offset { IntOffset(pillOffsetPx, 0) }
                    .width(tabWidth)
                    .fillMaxHeight()
                    .clip(CircleShape)
                    .background(
                        Brush.verticalGradient(
                            if (glass.dark) {
                                listOf(
                                    scheme.primary.copy(alpha = 0.32f),
                                    scheme.primary.copy(alpha = 0.16f),
                                )
                            } else {
                                listOf(
                                    Color.White.copy(alpha = 0.72f),
                                    scheme.primary.copy(alpha = 0.18f),
                                )
                            },
                        ),
                    )
                    .border(
                        width = 0.9.dp,
                        brush = Brush.linearGradient(
                            listOf(
                                Color.White.copy(alpha = if (glass.dark) 0.38f else 0.92f),
                                scheme.primary.copy(alpha = 0.30f),
                            ),
                        ),
                        shape = CircleShape,
                    ),
            )

            Row(
                modifier = Modifier.fillMaxSize(),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                for ((key, label) in tabs) {
                    val active = key == selectedKey
                    val interaction = remember(key) { MutableInteractionSource() }
                    val pressed by interaction.collectIsPressedAsState()
                    val pressScale by animateFloatAsState(
                        targetValue = if (pressed) 0.92f else 1f,
                        animationSpec = spring(dampingRatio = 0.55f, stiffness = Spring.StiffnessMedium),
                        label = "dock-item-scale",
                    )
                    val tint = if (active) scheme.primary else scheme.onSurfaceVariant
                    Column(
                        modifier = Modifier
                            .weight(1f)
                            .fillMaxHeight()
                            .clip(CircleShape)
                            .graphicsLayer {
                                scaleX = pressScale
                                scaleY = pressScale
                            }
                            .semantics(mergeDescendants = true) {
                                role = Role.Tab
                                selected = active
                            }
                            .clickable(
                                interactionSource = interaction,
                                indication = null,
                                onClick = { onSelect(key) },
                            ),
                        horizontalAlignment = Alignment.CenterHorizontally,
                        verticalArrangement = Arrangement.Center,
                    ) {
                        Glyph(key, null, Modifier.size(22.dp), tint)
                        Spacer(Modifier.height(2.dp))
                        AppText(
                            label,
                            style = MaterialTheme.typography.labelSmall,
                            color = tint,
                            maxLines = 1,
                        )
                    }
                }
            }
        }
    }
}
