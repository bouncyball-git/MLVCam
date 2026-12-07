// The recorded part of the frame, drawn over the preview: the rest dimmed, a frame around it.
// SPDX-License-Identifier: GPL-2.0-or-later
package org.mlvrec.app

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.util.AttributeSet
import android.view.View

class CropOverlay(context: Context, attrs: AttributeSet?) : View(context, attrs) {
    private val area = RectF()   // fractions of the view
    private var shown = false
    private val dim = Paint().apply { color = 0x88000000.toInt() }
    private val line = Paint().apply {
        color = 0xCCFFFFFF.toInt()
        style = Paint.Style.STROKE
        strokeWidth = 2 * resources.displayMetrics.density
    }

    // The recorded area (x, y, w, h) of the raw frame (rawW x rawH), turned as the preview shows the
    // sensor: by its orientation (90: the frame's top on the right), a front camera mirrored
    fun show(x: Int, y: Int, w: Int, h: Int, rawW: Int, rawH: Int, sensorOrientation: Int, front: Boolean) {
        if (rawW <= 0 || rawH <= 0) return
        var l = x.toFloat() / rawW
        var t = y.toFloat() / rawH
        var r = (x + w).toFloat() / rawW
        var b = (y + h).toFloat() / rawH
        when (sensorOrientation) {
            90 -> { val nl = 1 - b; val nt = l; val nr = 1 - t; val nb = r; l = nl; t = nt; r = nr; b = nb }
            180 -> { val nl = 1 - r; val nt = 1 - b; val nr = 1 - l; val nb = 1 - t; l = nl; t = nt; r = nr; b = nb }
            270 -> { val nl = t; val nt = 1 - r; val nr = b; val nb = 1 - l; l = nl; t = nt; r = nr; b = nb }
        }
        if (front) { val nl = 1 - r; r = 1 - l; l = nl }
        area.set(l, t, r, b)
        shown = !(l <= 0.001f && t <= 0.001f && r >= 0.999f && b >= 0.999f)
        invalidate()
    }

    override fun onDraw(canvas: Canvas) {
        if (!shown) return
        val w = width.toFloat()
        val h = height.toFloat()
        val l = area.left * w
        val t = area.top * h
        val r = area.right * w
        val b = area.bottom * h
        canvas.drawRect(0f, 0f, w, t, dim)
        canvas.drawRect(0f, b, w, h, dim)
        canvas.drawRect(0f, t, l, b, dim)
        canvas.drawRect(r, t, w, b, dim)
        canvas.drawRect(l, t, r, b, line)
    }
}
