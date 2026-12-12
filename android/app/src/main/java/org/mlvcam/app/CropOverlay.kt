// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The recorded part of the frame, drawn over the preview: the rest dimmed, a frame around it; and
// the point focused on, a box (white: focusing, green: in focus, red: not found). It covers the
// screen and places the picture itself, as the preview does (setShape): no layout when it changes.
// Full screen: the recorded part as large as fits (the rest round it as far as the screen goes),
// the preview placed alike (onViewport). Editing a free crop: its frame dragged (an edge, a corner,
// or inside it: moved), in the output's raw pixels.
package org.mlvcam.app

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.util.AttributeSet
import android.view.MotionEvent
import android.view.View
import kotlin.math.hypot
import kotlin.math.roundToInt

class CropOverlay(context: Context, attrs: AttributeSet?) : View(context, attrs) {
    private val area = RectF()   // fractions of the picture
    private val pic = RectF()    // the whole picture in the view (empty: none yet; full screen: past it)
    private var streamW = 0
    private var streamH = 0
    // the part of the picture fitted to the view (fractions: all of it, or the recorded area)
    private val viewport = RectF(0f, 0f, 1f, 1f)
    private var zoom: ValueAnimator? = null
    // (the part fitted, as it changes: the preview's to place the picture as this does)
    var onViewport: ((RectF) -> Unit)? = null
    // the recorded part shown as large as fits (when it is a part: not magnified, not editing)
    var fullScreen = false
        set(v) { if (v != field) { field = v; updateViewport(true) } }

    companion object {
        // The whole picture's place in a view w x h (`out`), its part `v` (fractions) as large as
        // fits, centred; the stream is the sensor's landscape (sw x sh) shown portrait. False: none
        fun placePicture(w: Int, h: Int, sw: Int, sh: Int, v: RectF, out: RectF): Boolean {
            if (sw <= 0 || sh <= 0 || w <= 0 || h <= 0 || v.width() <= 0 || v.height() <= 0) return false
            val ratio = sh.toDouble() / sw * v.width() / v.height()
            var pw = w.toDouble()
            var ph = h.toDouble()
            if (pw > ph * ratio) pw = ph * ratio else ph = pw / ratio
            val fw = pw / v.width()
            val fh = ph / v.height()
            val l = (w - pw) / 2 - v.left * fw
            val t = (h - ph) / 2 - v.top * fh
            out.set(l.toFloat(), t.toFloat(), (l + fw).toFloat(), (t + fh).toFloat())
            return true
        }
    }

    // The picture's shape: the preview stream's size (the sensor's landscape, shown portrait), as
    // large as fits, centred (PreviewView's own rule)
    fun setShape(w: Int, h: Int) {
        streamW = w
        streamH = h
        place()
        invalidate()
    }

    private fun place() {
        if (!placePicture(width, height, streamW, streamH, viewport, pic)) pic.setEmpty()
    }

    override fun onSizeChanged(w: Int, h: Int, ow: Int, oh: Int) = place()

    // The part fitted: the recorded area in full screen (a part of the picture, shown as it is),
    // else all; animated (`smooth`) or at once (a new picture or area)
    private fun updateViewport(smooth: Boolean) {
        val to = if (fullScreen && shown && !cropHidden && !editing) RectF(area) else RectF(0f, 0f, 1f, 1f)
        zoom?.cancel()
        zoom = null
        if (to == viewport) return
        fun set(r: RectF) {
            viewport.set(r)
            place()
            invalidate()
            onViewport?.invoke(RectF(viewport))
        }
        if (!smooth) return set(to)
        val from = RectF(viewport)
        zoom = ValueAnimator.ofFloat(0f, 1f).apply {
            duration = 260
            addUpdateListener {
                val k = it.animatedValue as Float
                set(RectF(from.left + (to.left - from.left) * k, from.top + (to.top - from.top) * k,
                    from.right + (to.right - from.right) * k, from.bottom + (to.bottom - from.bottom) * k))
            }
            start()
        }
    }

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
        coverW = rawW
        coverH = rawH
        orient = sensorOrientation
        mirrored = front
        val (ax, ay) = fromSensor(x.toFloat() / rawW, y.toFloat() / rawH, sensorOrientation, front)
        val (bx, by) = fromSensor((x + w).toFloat() / rawW, (y + h).toFloat() / rawH, sensorOrientation, front)
        val l = minOf(ax, bx)
        val t = minOf(ay, by)
        val r = maxOf(ax, bx)
        val b = maxOf(ay, by)
        area.set(l, t, r, b)
        shown = !(l <= 0.001f && t <= 0.001f && r >= 0.999f && b >= 0.999f)
        updateViewport(false)
        invalidate()
    }

    // the grid over the recorded frame (Assist.GRIDS: 0 none, 1 thirds, 2 golden, 3 the
    // diagonals, 4 the safe areas, 5 the golden spiral, `spiral` its way: 0..3, mirrored across,
    // then up and down): thin, fainter than the frame's marks
    var grid = 0
        set(v) { if (v != field) { field = v; invalidate() } }
    var spiral = 0
        set(v) { if (v != field) { field = v; invalidate() } }
    private val spiralPath = android.graphics.Path()
    private val gridLine = Paint().apply {
        color = 0x8CFFFFFF.toInt()
        style = Paint.Style.STROKE
        strokeWidth = 1f * resources.displayMetrics.density
        isAntiAlias = true
        setShadowLayer(1.5f * resources.displayMetrics.density, 0f, 0f, 0x66000000)   // (seen on white too)
    }

    private fun drawGrid(c: Canvas, l: Float, t: Float, r: Float, b: Float) {
        val w = r - l
        val h = b - t
        fun across(f: Float) = c.drawLine(l, t + f * h, r, t + f * h, gridLine)
        fun down(f: Float) = c.drawLine(l + f * w, t, l + f * w, b, gridLine)
        when (grid) {
            1 -> for (f in floatArrayOf(1 / 3f, 2 / 3f)) { across(f); down(f) }
            2 -> for (f in floatArrayOf(0.381966f, 0.618034f)) { across(f); down(f) }
            3 -> { c.drawLine(l, t, r, b, gridLine); c.drawLine(r, t, l, b, gridLine) }
            4 -> for (f in floatArrayOf(0.05f, 0.1f)) c.drawRect(l + f * w, t + f * h, r - f * w, b - f * h, gridLine)
            5 -> drawSpiral(c, l, t, r, b)
        }
    }

    // The golden spiral: a golden rectangle (phi x 1) cut into squares, each next one turned a
    // quarter, a quarter circle across each; the rectangle stretched over the frame (its long side
    // along the frame's), as editors lay it over a picture
    private fun drawSpiral(c: Canvas, l: Float, t: Float, r: Float, b: Float) {
        val phi = 1.6180339f
        val wide = r - l >= b - t
        val flipX = spiral and 1 != 0
        val flipY = spiral and 2 != 0
        // (the rectangle's u along the frame's long side, 0..phi; v across, 0..1)
        fun map(u: Float, v: Float): Pair<Float, Float> {
            var fx = if (wide) u / phi else v
            var fy = if (wide) v else u / phi
            if (flipX) fx = 1 - fx
            if (flipY) fy = 1 - fy
            return (l + fx * (r - l)) to (t + fy * (b - t))
        }
        spiralPath.reset()
        var x = 0f
        var y = 0f
        var w = phi
        var h = 1f
        var first = true
        for (k in 0 until 12) {
            // the square's side, its arc's centre and start (screen angles: 0 right, 90 down)
            val s: Float
            val cx: Float
            val cy: Float
            val a0: Float
            when (k % 4) {
                0 -> { s = h; cx = x + s; cy = y + s; a0 = 180f; x += s; w -= s }
                1 -> { s = w; cx = x; cy = y + s; a0 = 270f; y += s; h -= s }
                2 -> { s = h; cx = x + w - s; cy = y; a0 = 0f; w -= s }
                else -> { s = w; cx = x + s; cy = y + h - s; a0 = 90f; h -= s }
            }
            for (j in 0..16) {
                val a = Math.toRadians((a0 + 90f * j / 16).toDouble())
                val (px, py) = map(cx + s * Math.cos(a).toFloat(), cy + s * Math.sin(a).toFloat())
                if (first) { spiralPath.moveTo(px, py); first = false } else spiralPath.lineTo(px, py)
            }
        }
        c.drawPath(spiralPath, gridLine)
    }

    var cropHidden = false     // (the preview magnified: the recorded area not as shown)
        set(v) { if (v != field) { field = v; updateViewport(true) }; invalidate() }
    private var focusX = -1f   // fractions of the view (< 0: none)
    private var focusY = -1f
    private val focusBox = Paint().apply { style = Paint.Style.STROKE; strokeWidth = 2 * resources.displayMetrics.density }

    // The focus box's growth while the whole picture's shown for the magnifier (cropHidden): its
    // size kept as without (full screen: the recorded part's larger picture's), so it doesn't change
    // on screen; the camera's region the same (setMagnify's focusScale). 1: no full screen.
    fun boxScale(): Float {
        if (!fullScreen || !shown || editing) return 1f
        val a = RectF()
        val b = RectF()
        if (!placePicture(width, height, streamW, streamH, RectF(area), a) ||
            !placePicture(width, height, streamW, streamH, RectF(0f, 0f, 1f, 1f), b)) return 1f
        return (minOf(a.width(), a.height()) / minOf(b.width(), b.height())).coerceAtLeast(1f)
    }

    // The point focused on (picture fractions; negative: none); its box's colour
    fun showFocus(x: Float, y: Float, color: Int = 0xFFFFFFFF.toInt()) {
        if (x == focusX && y == focusY && color == focusBox.color) return
        focusX = x
        focusY = y
        focusBox.color = color
        invalidate()
    }

    // The raw frame's shape (show()'s); the part of it the preview shows (the camera crops a stream of
    // another shape from the sensor's middle): its width's and height's fractions
    private var coverW = 0
    private var coverH = 0
    private fun cover(): Pair<Float, Float> {
        if (streamW <= 0 || streamH <= 0 || coverW <= 0 || coverH <= 0) return 1f to 1f
        val ap = streamW.toFloat() / streamH
        val ar = coverW.toFloat() / coverH
        return if (ap < ar) ap / ar to 1f else 1f to ar / ap
    }

    // A point of the view (fractions) as the sensor sees it (the raw frame's fractions): show()'s turn undone
    fun toSensor(vx: Float, vy: Float, sensorOrientation: Int, front: Boolean): Pair<Float, Float> {
        val x = if (front) 1 - vx else vx
        val (u, v) = when (sensorOrientation) {
            90 -> vy to 1 - x
            180 -> 1 - x to 1 - vy
            270 -> 1 - vy to x
            else -> x to vy
        }
        val (kx, ky) = cover()
        return (u - 0.5f) * kx + 0.5f to (v - 0.5f) * ky + 0.5f
    }

    // A point of the raw frame (fractions) in the view's picture (fractions): toSensor's inverse
    private fun fromSensor(u0: Float, v0: Float, sensorOrientation: Int, front: Boolean): Pair<Float, Float> {
        val (kx, ky) = cover()
        val u = (u0 - 0.5f) / kx + 0.5f
        val v = (v0 - 0.5f) / ky + 0.5f
        val (x, y) = when (sensorOrientation) {
            90 -> 1 - v to u
            180 -> 1 - u to 1 - v
            270 -> v to 1 - u
            else -> u to v
        }
        return (if (front) 1 - x else x) to y
    }

    // --- a free crop's editing ---

    var editing = false
        private set
    private var rawW = 0
    private var rawH = 0
    private var orient = 90
    private var mirrored = false
    private val edit = RectF()   // the frame (raw pixels)
    // its shape kept (width / height; 0: free)
    var ratio = 0f
        private set
    // the frame as it changes (raw pixels, snapped: the width to 8, the height to 2), `done` at a drag's end
    var onEdit: ((Rect, Boolean) -> Unit)? = null
    private val minW = 256
    private val minH = 128

    // Editing begins on the frame x, y, w, h of a raw output rawW x rawH, turned as show()
    fun startEdit(x: Int, y: Int, w: Int, h: Int, rawW: Int, rawH: Int, sensorOrientation: Int, front: Boolean) {
        this.rawW = rawW
        this.rawH = rawH
        orient = sensorOrientation
        mirrored = front
        edit.set(x.toFloat(), y.toFloat(), (x + w).toFloat(), (y + h).toFloat())
        editing = true
        grab = 0
        updateViewport(true)
        invalidate()
    }

    fun stopEdit() {
        if (!editing) return
        editing = false
        updateViewport(true)
        invalidate()
    }

    // The frame's shape kept (0: free); the frame made so, about its centre, as large as it was
    // (width kept, unless the height then doesn't fit)
    fun setRatio(r: Float) {
        ratio = r
        if (!editing || r <= 0) return
        val cx = edit.centerX()
        val cy = edit.centerY()
        var w = edit.width()
        var h = w / r
        if (h > rawH) { h = rawH.toFloat(); w = h * r }
        if (w > rawW) { w = rawW.toFloat(); h = w / r }
        edit.set(cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2)
        inside(edit)
        report(true)
    }

    // The frame to the output's centre
    fun centreEdit() {
        if (!editing) return
        edit.offsetTo((rawW - edit.width()) / 2, (rawH - edit.height()) / 2)
        report(true)
    }

    // the frame snapped (its centre kept, within the output)
    fun editRect(): Rect {
        val w = ((edit.width() / 8).roundToInt() * 8).coerceIn(minW, rawW / 8 * 8)
        val h = ((if (ratio > 0) w / ratio else edit.height()) / 2).roundToInt().times(2).coerceIn(minH, rawH / 2 * 2)
        val x = ((edit.centerX() - w / 2f) / 2).roundToInt().coerceIn(0, (rawW - w) / 2) * 2
        val y = ((edit.centerY() - h / 2f) / 2).roundToInt().coerceIn(0, (rawH - h) / 2) * 2
        return Rect(x, y, x + w, y + h)
    }

    private fun report(done: Boolean) {
        if (done) { val r = editRect(); edit.set(r) }
        invalidate()
        onEdit?.invoke(editRect(), done)
    }

    // the frame moved back inside the output
    private fun inside(r: RectF) {
        r.offset(maxOf(0f, -r.left) - maxOf(0f, r.right - rawW), maxOf(0f, -r.top) - maxOf(0f, r.bottom - rawH))
    }

    // a point of the view in raw pixels; a raw point in the view
    private fun viewToRaw(x: Float, y: Float): Pair<Float, Float> {
        val (u, v) = toSensor((x - pic.left) / pic.width(), (y - pic.top) / pic.height(), orient, mirrored)
        return u * rawW to v * rawH
    }
    private fun rawToView(x: Float, y: Float): Pair<Float, Float> {
        val (u, v) = fromSensor(x / rawW, y / rawH, orient, mirrored)
        return pic.left + u * pic.width() to pic.top + v * pic.height()
    }

    // the drag: what it holds (0 none, 1 the frame: moved, 2 edges or a corner: gx, gy -1 the
    // low side, 1 the high, 0 neither), where it began (raw pixels), the frame then
    private var grab = 0
    private var gx = 0
    private var gy = 0
    private var downX = 0f
    private var downY = 0f
    private val start = RectF()
    private val lastGood = RectF()

    // A touch while editing (all of them are the editor's)
    fun editTouch(e: MotionEvent): Boolean {
        if (!editing || pic.isEmpty || rawW <= 0) return true
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                val (rx, ry) = viewToRaw(e.x, e.y)
                downX = rx
                downY = ry
                start.set(edit)
                lastGood.set(edit)
                // (the nearest corner, else edge, within a finger's reach; else inside: moved)
                val reach = 30 * resources.displayMetrics.density
                grab = 0
                var best = reach
                for (sx in -1..1) for (sy in -1..1) {
                    if (sx == 0 && sy == 0) continue
                    val px = if (sx < 0) edit.left else if (sx > 0) edit.right else edit.centerX()
                    val py = if (sy < 0) edit.top else if (sy > 0) edit.bottom else edit.centerY()
                    val (vx, vy) = rawToView(px, py)
                    // (an edge: anywhere along it)
                    val d = if (sx != 0 && sy != 0) hypot(vx - e.x, vy - e.y) * 0.8f else {
                        val (ax, ay) = rawToView(if (sx == 0) edit.left else px, if (sy == 0) edit.top else py)
                        val (bx, by) = rawToView(if (sx == 0) edit.right else px, if (sy == 0) edit.bottom else py)
                        segment(e.x, e.y, ax, ay, bx, by)
                    }
                    if (d < best) { best = d; grab = 2; gx = sx; gy = sy }
                }
                if (grab == 0 && edit.contains(rx, ry)) grab = 1
            }
            MotionEvent.ACTION_MOVE -> {
                if (grab == 0) return true
                val (rx, ry) = viewToRaw(e.x, e.y)
                val dx = rx - downX
                val dy = ry - downY
                val r = RectF(start)
                if (grab == 1) {
                    r.offset(dx, dy)
                    inside(r)
                } else {
                    if (gx < 0) r.left = (start.left + dx).coerceIn(0f, r.right - minW)
                    if (gx > 0) r.right = (start.right + dx).coerceIn(r.left + minW, rawW.toFloat())
                    if (gy < 0) r.top = (start.top + dy).coerceIn(0f, r.bottom - minH)
                    if (gy > 0) r.bottom = (start.bottom + dy).coerceIn(r.top + minH, rawH.toFloat())
                    if (ratio > 0) {
                        // (the width leads where an edge across it moves, else the height)
                        if (gx != 0) {
                            val h = r.width() / ratio
                            when {
                                gy < 0 -> r.top = r.bottom - h
                                gy > 0 -> r.bottom = r.top + h
                                else -> { val c = start.centerY(); r.top = c - h / 2; r.bottom = c + h / 2 }
                            }
                        } else {
                            val w = r.height() * ratio
                            val c = start.centerX()
                            r.left = c - w / 2
                            r.right = c + w / 2
                        }
                        // (out of the output, or too small: held where it was last right)
                        if (r.left < -0.5f || r.top < -0.5f || r.right > rawW + 0.5f || r.bottom > rawH + 0.5f ||
                            r.width() < minW || r.height() < minH) r.set(lastGood)
                    }
                }
                lastGood.set(r)
                edit.set(r)
                report(false)
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                if (grab != 0) report(true)
                grab = 0
            }
        }
        return true
    }

    // a point's distance to a segment (view pixels)
    private fun segment(px: Float, py: Float, ax: Float, ay: Float, bx: Float, by: Float): Float {
        val lx = bx - ax
        val ly = by - ay
        val len = lx * lx + ly * ly
        val k = if (len > 0) (((px - ax) * lx + (py - ay) * ly) / len).coerceIn(0f, 1f) else 0f
        return hypot(px - (ax + k * lx), py - (ay + k * ly))
    }

    private val handle = Paint().apply {
        color = 0xFFFFFFFF.toInt()
        style = Paint.Style.STROKE
        strokeWidth = 3.5f * resources.displayMetrics.density
        strokeCap = Paint.Cap.ROUND
        isAntiAlias = true
    }
    private val thin = Paint().apply {
        color = 0x80FFFFFF.toInt()
        style = Paint.Style.STROKE
        strokeWidth = 1f * resources.displayMetrics.density
        isAntiAlias = true
    }

    // the frame being edited: dimmed round it, its outline, the thirds, its corners and edges' middles held
    private fun drawEdit(canvas: Canvas) {
        val (ax, ay) = rawToView(edit.left, edit.top)
        val (bx, by) = rawToView(edit.right, edit.bottom)
        val l = minOf(ax, bx)
        val r = maxOf(ax, bx)
        val t = minOf(ay, by)
        val b = maxOf(ay, by)
        val w = width.toFloat()
        val h = height.toFloat()
        canvas.drawRect(0f, 0f, w, t, dim)
        canvas.drawRect(0f, b, w, h, dim)
        canvas.drawRect(0f, t, l, b, dim)
        canvas.drawRect(r, t, w, b, dim)
        canvas.drawRect(l, t, r, b, line)
        for (k in 1..2) {
            val x = l + (r - l) * k / 3
            val y = t + (b - t) * k / 3
            canvas.drawLine(x, t, x, b, thin)
            canvas.drawLine(l, y, r, y, thin)
        }
        val len = minOf(r - l, b - t) * 0.12f
        corners(canvas, l, t, r, b, len, handle)
        val m = len / 2
        val cx = (l + r) / 2
        val cy = (t + b) / 2
        canvas.drawLine(cx - m, t, cx + m, t, handle)
        canvas.drawLine(cx - m, b, cx + m, b, handle)
        canvas.drawLine(l, cy - m, l, cy + m, handle)
        canvas.drawLine(r, cy - m, r, cy + m, handle)
    }

    // Manual white balance's box: a square about (x, y) of the raw frame (fractions), its side
    // `size` of the frame's height (what Native.measureWhite averages; 0: none)
    private var measureSize = 0f
    private var measureX = 0.5f
    private var measureY = 0.5f

    // (a measure's outcome: the box flashes green, or red, fading back to white in 0.7 s)
    private var flashColor = 0
    private var flashAt = 0L
    private val flashPaint = Paint(Paint.ANTI_ALIAS_FLAG)

    fun flashMeasure(ok: Boolean) {
        flashColor = if (ok) 0xFF4CDB4C.toInt() else 0xFFFF5050.toInt()
        flashAt = android.os.SystemClock.uptimeMillis()
        invalidate()
    }

    fun setMeasureBox(size: Float, x: Float, y: Float) {
        measureSize = size
        measureX = x
        measureY = y
        invalidate()
    }

    private fun drawMeasure(canvas: Canvas) {
        if (measureSize <= 0 || coverW <= 0) return
        val hu = measureSize * coverH / coverW / 2
        val hv = measureSize / 2
        // (inside the frame, as the measure keeps it)
        val cx = measureX.coerceIn(hu, 1 - hu)
        val cy = measureY.coerceIn(hv, 1 - hv)
        val (ax, ay) = fromSensor(cx - hu, cy - hv, orient, mirrored)
        val (bx, by) = fromSensor(cx + hu, cy + hv, orient, mirrored)
        val l = pic.left + minOf(ax, bx) * pic.width()
        val r = pic.left + maxOf(ax, bx) * pic.width()
        val t = pic.top + minOf(ay, by) * pic.height()
        val b = pic.top + maxOf(ay, by) * pic.height()
        val f = (android.os.SystemClock.uptimeMillis() - flashAt) / 700f
        if (flashColor != 0 && f < 1f) {
            val a = 1f - f * f   // (held, then quickly away)
            flashPaint.style = Paint.Style.FILL
            flashPaint.color = flashColor and 0x00FFFFFF or ((0x40 * a).toInt() shl 24)
            canvas.drawRect(l, t, r, b, flashPaint)
            flashPaint.style = Paint.Style.STROKE
            flashPaint.strokeWidth = handle.strokeWidth * 2
            flashPaint.color = flashColor and 0x00FFFFFF or ((0xFF * a).toInt() shl 24)
            canvas.drawRect(l, t, r, b, flashPaint)
            postInvalidateOnAnimation()
        }
        canvas.drawRect(l, t, r, b, handle)
    }

    override fun onDraw(canvas: Canvas) {
        if (pic.isEmpty) return
        if (editing) return drawEdit(canvas)
        drawMeasure(canvas)
        if (focusX >= 0 && focusY >= 0) {
            // (the camera's region: a twelfth of the short side; magnified, the size it has without)
            val half = minOf(pic.width(), pic.height()) / 24f * (if (cropHidden) boxScale() else 1f)
            val cx = pic.left + focusX * pic.width()
            val cy = pic.top + focusY * pic.height()
            corners(canvas, cx - half, cy - half, cx + half, cy + half, half * 0.45f, focusBox)
        }
        if (cropHidden) return
        val x0 = maxOf(pic.left, 0f)
        val y0 = maxOf(pic.top, 0f)
        val x1 = minOf(pic.right, width.toFloat())
        val y1 = minOf(pic.bottom, height.toFloat())
        // (the whole picture recorded: the grid over it, no marks)
        if (!shown) {
            if (grid != 0) drawGrid(canvas, x0, y0, x1, y1)
            return
        }
        val l = (pic.left + area.left * pic.width()).coerceIn(x0, x1)
        val t = (pic.top + area.top * pic.height()).coerceIn(y0, y1)
        val r = (pic.left + area.right * pic.width()).coerceIn(x0, x1)
        val b = (pic.top + area.bottom * pic.height()).coerceIn(y0, y1)
        canvas.drawRect(x0, y0, x1, t, dim)
        canvas.drawRect(x0, b, x1, y1, dim)
        canvas.drawRect(x0, t, l, b, dim)
        canvas.drawRect(r, t, x1, b, dim)
        if (grid != 0) drawGrid(canvas, l, t, r, b)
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
