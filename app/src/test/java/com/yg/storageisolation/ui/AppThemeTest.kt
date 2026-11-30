// SPDX-License-Identifier: Apache-2.0
package com.yg.storageisolation.ui

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertNull
import org.junit.Test

class AppThemeTest {
    @Test
    fun parseAndFormatHexColor() {
        assertEquals(0xFF2563EB.toInt(), parseHexColor("#2563EB"))
        assertEquals(0xFF2563EB.toInt(), parseHexColor("2563eb"))
        assertNull(parseHexColor("#12345"))
        assertNull(parseHexColor("#ZZZZZZ"))
        assertEquals("#2563EB", formatHexColor(0xFF2563EB.toInt()))
    }

    @Test
    fun hslRoundTripPreservesAccent() {
        val original = 0xFF7C3AED.toInt()
        val hsl = argbToHsl(original)
        val restored = hslToArgb(hsl[0], hsl[1], hsl[2])
        assertEquals(original, restored)
    }

    @Test
    fun buildLiquidGlassColorSchemeDiffersByAccentAndMode() {
        val blueLight = buildLiquidGlassColorScheme(0xFF2563EB.toInt(), dark = false)
        val roseLight = buildLiquidGlassColorScheme(0xFFE11D48.toInt(), dark = false)
        val blueDark = buildLiquidGlassColorScheme(0xFF2563EB.toInt(), dark = true)
        assertNotEquals(blueLight.primary, roseLight.primary)
        assertNotEquals(blueLight.background, blueDark.background)
    }
}
