// The recorded part of the frame, drawn over the preview: the rest dimmed, a frame around it; and
// the point focused on, a box (white: focusing, green: in focus, red: not found). It covers the
// screen and places the picture itself, as the preview does (setShape): no layout when it changes.
// SPDX-License-Identifier: GPL-2.0-or-later
package org.mlvcam.app

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.util.AttributeSet
import android.view.View

class CropOverlay(context: Context, attrs: AttributeSet?) : View(context, attrs) {
    private val area = RectF()   // fractions of the picture
    private val pic = RectF()    // the picture in the view (empty: none yet)
    private var streamW = 0
    private var streamH = 0

    // The picture's shape: the preview stream's size (the sensor's landscape, shown portrait), as
    // large as fits, centred (PreviewView's own rule)
    fun setShape(w: Int, h: Int) {
        streamW = w
        streamH = h
        place()
        invalidate()
    }

    private fun place() {
        if (streamW <= 0 || width <= 0) return pic.setEmpty()
        val ratio = streamH.toDouble() / streamW
        var pw = width.toDouble()
        var ph = height.toDouble()
        if (pw > ph * ratio) pw = ph * ratio else ph = pw / ratio
        val l = ((width - pw) / 2).toFloat()
        val t = ((height - ph) / 2).toFloat()
        pic.set(l, t, l + pw.toFloat(), t + ph.toFloat())
    }

    override fun onSizeChanged(w: Int, h: Int, ow: Int, oh: Int) = place()

    // A point of the view as a fraction of the picture (null: off it, or no picture yet)
    fun toPicture(x: Float, y: Float): Pair<Float, Float>? {
        if (pic.isEmpty || !pic.contains(x, y)) return null
        return (x - pic.left) / pic.width() to (y - pic.top) / pic.height()
    }
    private var shown = false
    private val dim = Paint().apply { color = 0x88000000.toInt() }
    private val line = Paint().apply {
        color = 0xB3FFFFFF.toInt()
        style = Paint.Style.STROKE
        strokeWidth = 1.25f * resources.displayMetrics.density
        isAntiAlias = true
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

    var cropHidden = false     // (the preview magnified: the recorded area not as shown)
        set(v) { field = v; invalidate() }
    private var focusX = -1f   // fractions of the view (< 0: none)
    private var focusY = -1f
    private val focusBox = Paint().apply { style = Paint.Style.STROKE; strokeWidth = 2 * resources.displayMetrics.density }

    // The point focused on (picture fractions; negative: none); its box's colour
    fun showFocus(x: Float, y: Float, color: Int = 0xFFFFFFFF.toInt()) {
        if (x == focusX && y == focusY && color == focusBox.color) return
        focusX = x
        focusY = y
        focusBox.color = color
        invalidate()
    }

    // A point of the view (fractions) as the sensor sees it: show()'s turn undone
    fun toSensor(vx: Float, vy: Float, sensorOrientation: Int, front: Boolean): Pair<Float, Float> {
        val x = if (front) 1 - vx else vx
        return when (sensorOrientation) {
            90 -> vy to 1 - x
            180 -> 1 - x to 1 - vy
            270 -> 1 - vy to x
            else -> x to vy
        }
    }

    override fun onDraw(canvas: Canvas) {
        if (pic.isEmpty) return
        if (focusX >= 0 && focusY >= 0) {
            val half = minOf(pic.width(), pic.height()) / 24f   // (the camera's region: a twelfth of the short side)
            val cx = pic.left + focusX * pic.width()
            val cy = pic.top + focusY * pic.height()
            corners(canvas, cx - half, cy - half, cx + half, cy + half, half * 0.45f, focusBox)
        }
        if (!shown || cropHidden) return
        val x0 = pic.left
        val y0 = pic.top
        val x1 = pic.right
        val y1 = pic.bottom
        val l = x0 + area.left * pic.width()
        val t = y0 + area.top * pic.height()
        val r = x0 + area.right * pic.width()
        val b = y0 + area.bottom * pic.height()
        canvas.drawRect(x0, y0, x1, t, dim)
        canvas.drawRect(x0, b, x1, y1, dim)
        canvas.drawRect(x0, t, l, b, dim)
        canvas.drawRect(r, t, x1, b, dim)
        // the recorded frame: its corners, a cross at its centre (thin, as a camera's guides)
        corners(canvas, l, t, r, b, minOf(r - l, b - t) * 0.07f, line)
        val cx = (l + r) / 2
        val cy = (t + b) / 2
        val k = 9 * resources.displayMetrics.density
        canvas.drawLine(cx - k, cy, cx + k, cy, line)
        canvas.drawLine(cx, cy - k, cx, cy + k, line)
    }

    private fun corners(c: Canvas, l: Float, t: Float, r: Float, b: Float, len: Float, p: Paint) {
        c.drawLine(l, t, l + len, t, p); c.drawLine(l, t, l, t + len, p)
        c.drawLine(r, t, r - len, t, p); c.drawLine(r, t, r, t + len, p)
        c.drawLine(l, b, l + len, b, p); c.drawLine(l, b, l, b - len, p)
        c.drawLine(r, b, r - len, b, p); c.drawLine(r, b, r, b - len, p)
    }
}
