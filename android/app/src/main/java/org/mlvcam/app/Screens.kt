// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The phone's screen, for the pictures made from the raw data (the player's, its stills', the
// browser's thumbnails): HDR (HLG) where it shows it, else wide colour (Display P3), else sRGB; the
// window told, so Android maps them to the screen as it is (its gamut, its brightness, its HDR
// headroom). The kinds are Native's `display`.
package org.mlvcam.app

import android.content.Context
import android.content.pm.ActivityInfo
import android.graphics.Bitmap
import android.graphics.ColorSpace
import android.hardware.display.DisplayManager
import android.os.Build
import android.view.Display
import android.view.Window

internal const val SCREEN_SRGB = 1
internal const val SCREEN_P3 = 2
internal const val SCREEN_HLG = 3

object Screens {
    // HDR if it shows HLG (Android 14 on: an app's HDR drawn into its window), wide colour if it
    // has it, else sRGB
    fun kind(context: Context): Int {
        val d = context.getSystemService(DisplayManager::class.java)?.getDisplay(Display.DEFAULT_DISPLAY) ?: return SCREEN_SRGB
        @Suppress("DEPRECATION")
        val hlg = d.isHdr && d.hdrCapabilities?.supportedHdrTypes?.contains(Display.HdrCapabilities.HDR_TYPE_HLG) == true
        return when {
            hlg && Build.VERSION.SDK_INT >= 34 -> SCREEN_HLG
            d.isWideColorGamut -> SCREEN_P3
            else -> SCREEN_SRGB
        }
    }

    // The kind a bitmap can hold: 10 bits from Android 13, HLG's colours from 14
    fun forBitmaps(kind: Int): Int = when {
        kind == SCREEN_HLG && Build.VERSION.SDK_INT >= 34 -> SCREEN_HLG
        kind != SCREEN_SRGB && Build.VERSION.SDK_INT >= 33 -> SCREEN_P3
        else -> SCREEN_SRGB
    }

    // A bitmap for pictures of that kind (forBitmaps'): HLG's or P3's colours in 10 bits, else
    // sRGB's in 8; null: no memory for it
    fun bitmap(kind: Int, w: Int, h: Int): Bitmap? = runCatching {
        if (kind != SCREEN_SRGB && Build.VERSION.SDK_INT >= 33) {
            val space = ColorSpace.get(if (kind == SCREEN_HLG && Build.VERSION.SDK_INT >= 34) ColorSpace.Named.BT2020_HLG else ColorSpace.Named.DISPLAY_P3)
            Bitmap.createBitmap(w, h, Bitmap.Config.RGBA_1010102, false, space)
        } else {
            Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
        }
    }.getOrNull()

    // The window shows that kind (HDR's: the panel brighter for it)
    fun show(window: Window, kind: Int) {
        val mode = when (kind) {
            SCREEN_HLG -> ActivityInfo.COLOR_MODE_HDR
            SCREEN_P3 -> ActivityInfo.COLOR_MODE_WIDE_COLOR_GAMUT
            else -> ActivityInfo.COLOR_MODE_DEFAULT
        }
        if (window.colorMode != mode) window.colorMode = mode
    }
}
