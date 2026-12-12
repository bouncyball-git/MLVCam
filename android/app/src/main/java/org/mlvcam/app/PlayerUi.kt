// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The player's controls, in the recorder's look (glass, thin rims, white marks): drawn icons on
// glass discs, the play button, the timeline, the sound's meters and volume.
package org.mlvcam.app

import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import java.util.Locale
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

enum class Glyph { CLOSE, START, BACK, FORWARD, END, LOOP, PREV, NEXT, INFO, SCOPE, LOOK }

// A round glass button with a drawn mark; `on`: a toggle's state (its mark green-dotted)
class IconButton(context: Context, val glyph: Glyph, private val sizeDp: Float = 40f) : View(context) {
    var on = false
        set(v) { field = v; invalidate() }
    var isToggle = false
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG)
    private val rim = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = dp(0.75f); color = Look.EDGE }
    private val mark = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.TEXT }
    private val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Look.TEXT; style = Paint.Style.STROKE; strokeWidth = dp(1.8f); strokeCap = Paint.Cap.ROUND; strokeJoin = Paint.Join.ROUND
    }
    private val dot = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.GOOD }
    private val path = Path()

    init {
        isClickable = true
        contentDescription = glyph.name.lowercase(Locale.US)
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) = setMeasuredDimension(dpi(sizeDp), dpi(sizeDp))

    override fun drawableStateChanged() {
        super.drawableStateChanged()
        invalidate()
    }

    override fun setEnabled(enabled: Boolean) {
        super.setEnabled(enabled)
        alpha = if (enabled) 1f else 0.35f
    }

    override fun onDraw(c: Canvas) {
        val cx = width / 2f
        val cy = height / 2f
        val r = min(width, height) / 2f - dp(1f)
        fill.color = if (isPressed) 0x8C000000.toInt() else Look.PANEL
        c.drawCircle(cx, cy, r, fill)
        c.drawCircle(cx, cy, r, rim)
        val s = r * 0.36f   // (the mark's half size)
        val alpha = if (isToggle && !on) 0x99 else 0xF2
        mark.alpha = alpha
        stroke.alpha = alpha
        path.reset()
        fun tri(x: Float, w: Float, left: Boolean) {   // (a triangle `w` wide from x, pointing left or right)
            if (left) { path.moveTo(x + w, cy - s); path.lineTo(x, cy); path.lineTo(x + w, cy + s) }
            else { path.moveTo(x, cy - s); path.lineTo(x + w, cy); path.lineTo(x, cy + s) }
            path.close()
        }
        fun bar(x: Float) = c.drawRoundRect(RectF(x - dp(1.2f), cy - s, x + dp(1.2f), cy + s), dp(1f), dp(1f), mark)
        when (glyph) {
            Glyph.CLOSE -> {
                c.drawLine(cx - s * 0.8f, cy - s * 0.8f, cx + s * 0.8f, cy + s * 0.8f, stroke)
                c.drawLine(cx + s * 0.8f, cy - s * 0.8f, cx - s * 0.8f, cy + s * 0.8f, stroke)
            }
            Glyph.INFO -> {
                // (an "i": its dot, its stem)
                c.drawCircle(cx, cy - s * 0.78f, dp(1.7f), mark)
                c.drawRoundRect(RectF(cx - dp(1.3f), cy - s * 0.32f, cx + dp(1.3f), cy + s), dp(1.2f), dp(1.2f), mark)
            }
            Glyph.SCOPE -> {
                // (a histogram's look: bars of four heights on a base line)
                val w = s * 0.42f
                val hs = floatArrayOf(0.7f, 1.6f, 1.1f, 0.5f)
                for (i in 0 until 4) {
                    val x = cx - s + i * (2 * s / 4) + (2 * s / 4 - w) / 2
                    c.drawRoundRect(RectF(x, cy + s - hs[i] * s, x + w, cy + s), dp(0.8f), dp(0.8f), mark)
                }
            }
            Glyph.LOOK -> {
                // (contrast's mark: a circle, its right half filled)
                c.drawCircle(cx, cy, s, stroke)
                c.drawArc(RectF(cx - s, cy - s, cx + s, cy + s), -90f, 180f, true, mark)
            }
            Glyph.START -> { bar(cx - s); tri(cx - s + dp(1.5f), s * 0.9f, true); tri(cx - s * 0.1f, s * 0.9f, true) }
            Glyph.END -> { bar(cx + s); tri(cx + s - dp(1.5f) - s * 0.9f, s * 0.9f, false); tri(cx + s * 0.1f - s * 0.9f, s * 0.9f, false) }
            Glyph.BACK -> { bar(cx - s * 0.7f); tri(cx - s * 0.7f + dp(2.5f), s * 1.3f, true) }
            Glyph.FORWARD -> { bar(cx + s * 0.7f); tri(cx + s * 0.7f - dp(2.5f) - s * 1.3f, s * 1.3f, false) }
            Glyph.PREV -> { path.moveTo(cx + s * 0.4f, cy - s); path.lineTo(cx - s * 0.5f, cy); path.lineTo(cx + s * 0.4f, cy + s) }
            Glyph.NEXT -> { path.moveTo(cx - s * 0.4f, cy - s); path.lineTo(cx + s * 0.5f, cy); path.lineTo(cx - s * 0.4f, cy + s) }
            Glyph.LOOP -> {
                // (two arcs round, an arrowhead on each: the clip again)
                val o = RectF(cx - s, cy - s * 0.75f, cx + s, cy + s * 0.75f)
                c.drawArc(o, 200f, 140f, false, stroke)
                c.drawArc(o, 20f, 140f, false, stroke)
                val a = dp(3f)
                val p1x = cx + s * 0.94f; val p1y = cy - s * 0.26f
                c.drawLine(p1x, p1y, p1x - a, p1y - a * 0.6f, stroke); c.drawLine(p1x, p1y, p1x + a * 0.5f, p1y - a, stroke)
                val p2x = cx - s * 0.94f; val p2y = cy + s * 0.26f
                c.drawLine(p2x, p2y, p2x + a, p2y + a * 0.6f, stroke); c.drawLine(p2x, p2y, p2x - a * 0.5f, p2y + a, stroke)
                if (on) c.drawCircle(cx, cy + r * 0.62f, dp(2.2f), dot)
            }
        }
        if (!path.isEmpty) {
            if (glyph == Glyph.PREV || glyph == Glyph.NEXT) c.drawPath(path, stroke) else c.drawPath(path, mark)
        }
    }
}

// The play button: a large glass disc in a thin ring, a white triangle or two bars
class PlayButton(context: Context, private val sizeDp: Float = 54f) : View(context) {
    var playing = false
        set(v) { if (field != v) { field = v; invalidate() } }
    private val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x8C000000.toInt() }
    private val rim = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x59FFFFFF; style = Paint.Style.STROKE; strokeWidth = dp(1.2f) }
    private val disc = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xF2FFFFFF.toInt() }
    private val mark = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFF101214.toInt() }
    private val path = Path()

    init {
        isClickable = true
        contentDescription = "play"
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) = setMeasuredDimension(dpi(sizeDp), dpi(sizeDp))

    override fun drawableStateChanged() {
        super.drawableStateChanged()
        invalidate()
    }

    override fun onDraw(c: Canvas) {
        val cx = width / 2f
        val cy = height / 2f
        val r = min(width, height) / 2f - dp(1f)
        c.drawCircle(cx, cy, r, ring)
        c.drawCircle(cx, cy, r, rim)
        val d = r * 0.74f * (if (isPressed) 0.93f else 1f)
        c.drawCircle(cx, cy, d, disc)
        val s = d * 0.38f
        if (playing) {
            val w = s * 0.42f
            c.drawRoundRect(RectF(cx - s * 0.62f - w / 2, cy - s, cx - s * 0.62f + w / 2, cy + s), dp(1.5f), dp(1.5f), mark)
            c.drawRoundRect(RectF(cx + s * 0.62f - w / 2, cy - s, cx + s * 0.62f + w / 2, cy + s), dp(1.5f), dp(1.5f), mark)
        } else {
            path.reset()
            path.moveTo(cx - s * 0.7f, cy - s * 1.05f)
            path.lineTo(cx + s * 1.1f, cy)
            path.lineTo(cx - s * 0.7f, cy + s * 1.05f)
            path.close()
            c.drawPath(path, mark)
        }
    }
}

// The timeline: a thin track, the part played bright, a handle; dragged anywhere along it, it
// scrubs (a bubble over the handle says the timecode, drawn above the bar: the parents mustn't
// clip); ticks at each second (or ten) when they fit
class TimelineBar(context: Context) : View(context) {
    var frames = 1
        set(v) { field = max(1, v); invalidate() }
    var fps = 24.0
    // the frame shown (the player's; ignored while dragging: the drag's own)
    var frame: Int
        get() = pos
        set(v) { if (!dragging && pos != v) { pos = v; invalidate() } }
    private var pos = 0
    var onScrub: ((Int) -> Unit)? = null      // (each frame passed while dragging)
    var onDrag: ((Boolean) -> Unit)? = null   // (started, ended)
    var timecode: (Int) -> String = { it.toString() }
    var dragging = false
        private set

    private val track = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x40FFFFFF }
    private val played = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.TEXT }
    private val tick = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x59FFFFFF; strokeWidth = dp(1f) }
    private val handle = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFFFFFFF.toInt(); setShadowLayer(dp(3f), 0f, dp(1f), 0x80000000.toInt()) }
    private val bubble = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xE6101214.toInt() }
    private val bubbleRim = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.EDGE; style = Paint.Style.STROKE; strokeWidth = dp(0.75f) }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Look.TEXT; textSize = dp(12f); typeface = Look.SANS_BOLD; textAlign = Paint.Align.CENTER; fontFeatureSettings = "tnum"
    }

    init {
        isClickable = true
    }

    private val pad get() = dp(10f)
    private val bubbleH get() = dp(26f)

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) =
        setMeasuredDimension(MeasureSpec.getSize(widthMeasureSpec), dpi(26f))   // (the bubble over it, outside: its parents don't clip)

    private fun xOf(f: Int) = pad + (width - 2 * pad) * (if (frames > 1) f.toFloat() / (frames - 1) else 0f)
    private fun frameAt(x: Float) = (((x - pad) / (width - 2 * pad)) * (frames - 1)).roundToInt().coerceIn(0, frames - 1)

    override fun onDraw(c: Canvas) {
        val cy = height / 2f - dp(2f)
        val h = dp(if (dragging) 5f else 3.5f)
        val left = pad
        val right = width - pad
        c.drawRoundRect(RectF(left, cy - h / 2, right, cy + h / 2), h, h, track)
        // (ticks: each second, or each ten when seconds crowd)
        val seconds = (frames - 1) / fps
        if (seconds > 0) {
            val span = right - left
            val step = listOf(1.0, 5.0, 10.0, 30.0, 60.0).firstOrNull { span / (seconds / it) >= dp(14f) }
            if (step != null) {
                var t = step
                while (t < seconds) {
                    val x = left + (span * (t / seconds)).toFloat()
                    c.drawLine(x, cy + h / 2 + dp(3f), x, cy + h / 2 + dp(6f), tick)
                    t += step
                }
            }
        }
        val x = xOf(frame)
        c.drawRoundRect(RectF(left, cy - h / 2, x, cy + h / 2), h, h, played)
        c.drawCircle(x, cy, dp(if (dragging) 9f else 7f), handle)
        if (dragging) {
            val t = timecode(frame)
            val w = text.measureText(t) + dp(20f)
            val bx = x.coerceIn(w / 2, width - w / 2)
            val r = RectF(bx - w / 2, cy - dp(32f) - bubbleH, bx + w / 2, cy - dp(32f))   // (over the times above the bar, not on them)
            c.drawRoundRect(r, bubbleH / 2, bubbleH / 2, bubble)
            c.drawRoundRect(r, bubbleH / 2, bubbleH / 2, bubbleRim)
            c.drawText(t, bx, r.centerY() + text.textSize / 3, text)
        }
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                parent?.requestDisallowInterceptTouchEvent(true)
                dragging = true
                e0 = true
                onDrag?.invoke(true)
                scrubTo(e.x)
            }
            MotionEvent.ACTION_MOVE -> scrubTo(e.x)
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                scrubTo(e.x)
                dragging = false
                onDrag?.invoke(false)
                invalidate()
            }
        }
        return true
    }

    private fun scrubTo(x: Float) {
        val f = frameAt(x)
        val changed = f != pos
        pos = f
        invalidate()
        if (changed || e0) onScrub?.invoke(f)
        e0 = false
    }

    private var e0 = false   // (the drag's first point: scrubbed to even where it already is)
}

// The sound (KAAPlay's meters): each channel a row of 30 dots, 1.5 dB a dot from -36 dB, its level
// after the volume: green up to -9 dB, then two dots each yellow (-9 to -6), amber (-6 to -3) and
// orange (-3 to 0); over 0 dB (a boost can take it there) five hot dots, lit as far as the level
// reaches (to +7.5 dB), and the last, the clip dot, lit by any sample over full scale and held a
// moment; the peak held a moment too, a white dot (the level up at once, down at 24 dB a second:
// the peaks come a few ms of sound at a time, not each screen frame, and between them it would
// flicker). L above, R below, and between them the fader,
// in dB on the meters' scale: its knob's centre at a level's place there, so 0 dB sits right under
// the meters' 0 dB (a small mark the knob covers there); to about +8.5 dB, in 0.5 dB steps; dragged
// or tapped along; a double tap on the knob puts it back to 0 dB; at its left end, off. Muted, it's
// shown at its left end. `source`: {channels (0: none), dB L, dB R, L clipped, R clipped}, the
// peaks since its last call, read each screen frame while shown
class SoundStrip(context: Context) : View(context) {
    companion object {
        const val DOTS = 30
        const val ZERO = 24          // (dots under 0 dB)
        const val STEP = 1.5f        // (dB a dot)
        const val FLOOR = -ZERO * STEP
        private const val CLIP_HOLD_NS = 1_500_000_000L
        private val COLOURS = intArrayOf(0xFF4CD97B.toInt(), 0xFFFFD60A.toInt(), 0xFFFFB21F.toInt(), 0xFFFF8A1F.toInt(), 0xFFFF4D2E.toInt(), 0xFFFF1F1F.toInt())
    }
    var source: (() -> DoubleArray)? = null
    // the volume in dB (the fader's ends: minDb, off, and maxDb), muted
    var db = 0f
        set(v) { val c = ((v * 2).roundToInt() / 2f).coerceIn(minDb, maxDb); if (field != c) { field = c; invalidate() } }
    var muted = false
        set(v) { if (field != v) { field = v; invalidate() } }
    var onChange: ((Float) -> Unit)? = null
    private var channels = 2
    private val level = doubleArrayOf(-100.0, -100.0)   // (dB, as shown)
    private val lit = FloatArray(2)
    private val peaks = FloatArray(2)    // (the held peak, in dots)
    private val clippedAt = LongArray(2)
    private var lastNs = 0L
    private val dot = Paint(Paint.ANTI_ALIAS_FLAG)
    private val track = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x47FFFFFF }
    private val filled = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.TEXT }
    private val zeroMark = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.DIM }
    private val knob = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.TEXT }
    private val tick = object : Runnable {
        override fun run() {
            step()
            if (isShown) postOnAnimation(this)
        }
    }

    init {
        isClickable = true
        contentDescription = "volume"
    }

    private val knobR get() = dp(4.5f)
    // (the fader's ends: the knob's centre within the strip)
    val minDb get() = if (width > 0) FLOOR + DOTS * STEP * knobR / width else -35f
    val maxDb get() = if (width > 0) FLOOR + DOTS * STEP * (width - knobR) / width else 8.5f
    val off get() = db <= minDb + 0.01f

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) =
        setMeasuredDimension(MeasureSpec.getSize(widthMeasureSpec), dpi(30f))

    override fun onVisibilityChanged(changedView: View, visibility: Int) {
        super.onVisibilityChanged(changedView, visibility)
        removeCallbacks(tick)
        if (isShown) postOnAnimation(tick)
    }

    override fun onDetachedFromWindow() {
        removeCallbacks(tick)
        super.onDetachedFromWindow()
    }

    override fun setEnabled(enabled: Boolean) {
        super.setEnabled(enabled)
        alpha = if (enabled) 1f else 0.35f
    }

    private fun step() {
        val v = source?.invoke() ?: return
        val now = System.nanoTime()
        val dt = if (lastNs == 0L) 0.0 else ((now - lastNs) / 1e9).coerceIn(0.0, 0.2)
        val frames = (dt * 60).toFloat()
        lastNs = now
        if (v[0] > 0) channels = v[0].toInt()
        for (c in 0..1) {
            val d = if (v[0] > 0) v[1 + c] else -100.0
            if (v.size > 3 + c && v[3 + c] > 0) clippedAt[c] = now
            level[c] = maxOf(d, level[c] - 24 * dt)
            // (the dots the level lights: one right on a dot's top edge lights up to that edge)
            lit[c] = kotlin.math.ceil((level[c] - FLOOR) / STEP - 0.01).toFloat().coerceIn(0f, (DOTS - 1).toFloat())
            peaks[c] = maxOf(lit[c], peaks[c] - 0.05f * frames)
        }
        invalidate()
    }

    private fun xOf(db: Float) = (db - FLOOR) / (DOTS * STEP) * width

    override fun onDraw(c: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        val r = dp(1.5f)          // (a dot's: 3 dp)
        val gap = dp(4f)
        val faderH = dp(9f)
        val top = (h - (2 * r * 2 + 2 * gap + faderH)) / 2
        val pitch = w / DOTS
        val now = System.nanoTime()
        for (k in 0..1) {
            val ch = if (channels >= 2) k else 0
            val cy = if (k == 0) top + r else top + 2 * r + 2 * gap + faderH + r
            val n = lit[ch].toInt()
            val peakDot = kotlin.math.ceil(peaks[ch]).toInt() - 1
            for (i in 0 until DOTS) {
                dot.color = when {
                    i == DOTS - 1 -> if (now - clippedAt[ch] < CLIP_HOLD_NS) COLOURS[5] else 0x2EFFFFFF
                    i < n -> {
                        val under = ZERO - i   // (dots from 0 dB down: 1 and 2 -3 dB's, 3 and 4 -6's, 5 and 6 -9's)
                        when { under <= 0 -> COLOURS[4]; under <= 2 -> COLOURS[3]; under <= 4 -> COLOURS[2]; under <= 6 -> COLOURS[1]; else -> COLOURS[0] }
                    }
                    i == peakDot && i < ZERO -> 0xFFFFFFFF.toInt()
                    else -> 0x2EFFFFFF
                }
                c.drawCircle((i + 0.5f) * pitch, cy, r, dot)
            }
        }
        // the fader: its 0 dB mark, the track (bright up to the knob), the knob
        val fy = top + 2 * r + gap + faderH / 2
        val zx = w * ZERO / DOTS
        c.drawRect(zx - dp(0.5f), fy - faderH / 2, zx + dp(0.5f), fy + faderH / 2, zeroMark)
        val shown = if (muted) minDb else db
        val kx = xOf(shown).coerceIn(knobR, w - knobR)
        val th = dp(4f)
        c.drawRoundRect(RectF(0f, fy - th / 2, w, fy + th / 2), th / 2, th / 2, track)
        c.drawRoundRect(RectF(0f, fy - th / 2, kx, fy + th / 2), th / 2, th / 2, filled)
        c.drawCircle(kx, fy, knobR, knob)
    }

    private var downX = 0f
    private var lastUpNs = 0L
    private var lastUpX = 0f
    private var moved = false

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (!isEnabled) return false
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                parent?.requestDisallowInterceptTouchEvent(true)
                downX = e.x
                moved = false
                // (a double tap, anywhere on it: back to 0 dB)
                if (System.nanoTime() - lastUpNs < 300_000_000L && kotlin.math.abs(e.x - lastUpX) < dp(24f)) {
                    lastUpNs = 0L
                    db = 0f
                    onChange?.invoke(db)
                    moved = true
                    return true
                }
            }
            MotionEvent.ACTION_MOVE -> {
                if (!moved && kotlin.math.abs(e.x - downX) < dp(3f)) return true
                moved = true
            }
            MotionEvent.ACTION_UP -> {
                if (moved) return true
                lastUpNs = System.nanoTime()
                lastUpX = e.x
            }
            else -> return true
        }
        db = FLOOR + DOTS * STEP * e.x / width
        onChange?.invoke(db)
        return true
    }
}

// A file's information as a modal over the player: a compact card (the browser's look, 85% opaque:
// the picture seen through it, not dimmed around it) with its name and ✕, then sections of label
// and value (`setText`: lines "#Section" and "label\tvalue"), as tall as they are (scrolled past 85%
// of the screen); a tap outside the card, ✕ or Back closes it
class InfoPanel(context: Context) : FrameLayout(context) {
    var onClose: (() -> Unit)? = null
    private val regular = android.graphics.Typeface.create("sans-serif", android.graphics.Typeface.NORMAL)
    private val medium = android.graphics.Typeface.create("sans-serif-medium", android.graphics.Typeface.NORMAL)
    private val title = TextView(context).apply {
        setTextColor(Look.TEXT); textSize = 13f; typeface = medium; isSingleLine = true
        ellipsize = android.text.TextUtils.TruncateAt.MIDDLE
    }
    private val rows = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
    private var maxCardH = Int.MAX_VALUE
    // (as tall as its rows, at most maxCardH: the rows' scroll takes what's over)
    private val card = object : LinearLayout(context) {
        override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
            val h = min(MeasureSpec.getSize(heightMeasureSpec), maxCardH)
            super.onMeasure(widthMeasureSpec, MeasureSpec.makeMeasureSpec(h, MeasureSpec.AT_MOST))
        }
    }.apply {
        orientation = LinearLayout.VERTICAL
        background = panelDrawable(this, 14f, 0xD9101214.toInt())
        setPadding(dpi(14f), dpi(8f), dpi(8f), dpi(10f))
        isClickable = true   // (a tap on it isn't outside)
    }

    init {
        setOnClickListener { onClose?.invoke() }
        val head = LinearLayout(context).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        head.addView(title, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        head.addView(IconButton(context, Glyph.CLOSE, 26f).apply { setOnClickListener { onClose?.invoke() } })
        card.addView(head)
        card.addView(ScrollView(context).apply { isVerticalScrollBarEnabled = false; addView(rows) },
            LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        addView(card, LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER))
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        // (the card: at most 340 dp wide, 85 % of the height)
        val w = MeasureSpec.getSize(widthMeasureSpec)
        val h = MeasureSpec.getSize(heightMeasureSpec)
        val lp = card.layoutParams as LayoutParams
        lp.width = minOf(w - dpi(24f), dpi(340f))
        maxCardH = (h * 0.85f).toInt().coerceAtMost(h - dpi(24f))
        super.onMeasure(widthMeasureSpec, heightMeasureSpec)
    }

    fun setTitle(name: String) { title.text = name }

    fun setText(text: String) {
        rows.removeAllViews()
        for (raw in text.lines()) {
            if (raw.isBlank()) continue
            if (raw.startsWith("#")) {
                rows.addView(TextView(context).apply {
                    this.text = raw.substring(1).uppercase(Locale.US)
                    setTextColor(Look.DIM); textSize = 9f; typeface = medium; letterSpacing = 0.1f
                    setPadding(0, dpi(9f), 0, dpi(2f))
                })
                continue
            }
            val (k, v) = raw.split("\t", limit = 2).let { it[0] to it.getOrElse(1) { "" } }
            val row = LinearLayout(context).apply { orientation = LinearLayout.HORIZONTAL; setPadding(0, dpi(1.5f), 0, dpi(1.5f)) }
            row.addView(TextView(context).apply {
                this.text = k; setTextColor(Look.DIM); textSize = 11f; typeface = regular
            }, LinearLayout.LayoutParams(dpi(104f), ViewGroup.LayoutParams.WRAP_CONTENT))
            row.addView(TextView(context).apply {
                this.text = v; setTextColor(Look.TEXT); textSize = 11f; typeface = regular; fontFeatureSettings = "tnum"
                setTextIsSelectable(true)
            }, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            rows.addView(row)
        }
    }
}

// A slider's track filled from its middle (0) to the thumb: values either side of 0; a tick at 0
class CentreTrack(context: Context) : android.graphics.drawable.Drawable() {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val h = context.resources.displayMetrics.density * 3f
    override fun onLevelChange(level: Int): Boolean { invalidateSelf(); return true }
    override fun draw(c: Canvas) {
        val b = bounds
        val cy = b.exactCenterY()
        val mid = b.exactCenterX()
        val at = b.left + b.width() * level / 10000f
        paint.color = 0x66FFFFFF
        c.drawRoundRect(RectF(b.left.toFloat(), cy - h / 2, b.right.toFloat(), cy + h / 2), h / 2, h / 2, paint)
        paint.color = Look.REC
        c.drawRect(min(mid, at), cy - h / 2, max(mid, at), cy + h / 2, paint)
        paint.color = 0xCCFFFFFF.toInt()
        c.drawRect(mid - h / 4, cy - h * 1.3f, mid + h / 4, cy + h * 1.3f, paint)
    }
    override fun setAlpha(alpha: Int) {}
    override fun setColorFilter(colorFilter: android.graphics.ColorFilter?) {}
    @Deprecated("Drawable's") override fun getOpacity() = android.graphics.PixelFormat.TRANSLUCENT
}

// The look over the data (the player's: every clip's and still's alike), on two tabs. Sliders, in
// two columns (one, the second under it, if narrow): exposure (in tenths of a stop), contrast,
// vibrance, saturation (-128 .. 128); blacks, whites, shadows, highlights (-100 .. 100). Wheels:
// lift, gamma, gain and offset, each a colour (its puck, x and y: -100 .. 100 across the disc) and a
// level (-100 .. 100). `values`: those 20 (the first column's 4, each wheel's x, y, level, then the
// second column's 4); all 0: the data's own. A small card that floats: dragged anywhere by any of it but its sliders, wheels and buttons
// (`onDrag` each step's offset); a tap on a value, a double tap on a slider or a wheel puts it back
// to 0, Reset the tab's all.
class LookPanel(context: Context, values: IntArray, wheelsFirst: Boolean) : LinearLayout(context) {
    var onChange: ((IntArray) -> Unit)? = null
    var onClose: (() -> Unit)? = null
    var onDrag: ((Float, Float) -> Unit)? = null
    var onTab: ((Boolean) -> Unit)? = null   // (wheels or not: shown)
    var wheels = wheelsFirst   // (the tab shown)
        private set
    private val values = values.copyOf(LOOK_VALUES)
    // (each slider: its name, its span either way, its place in `values`)
    private val ranges = listOf(Triple("Exposure", 30, 0), Triple("Contrast", 128, 1), Triple("Vibrance", 128, 2),
        Triple("Saturation", 128, 3), Triple("Blacks", 100, 16), Triple("Whites", 100, 17), Triple("Shadows", 100, 18),
        Triple("Highlights", 100, 19))
    private val rows = ranges.map { (name, _, _) -> sliderRow(context, name, 68f) }
    private val columns = List(2) { LinearLayout(context).apply { orientation = VERTICAL } }
    private val sliders = LinearLayout(context).apply { orientation = HORIZONTAL }
    private val wheelBox = LinearLayout(context).apply { orientation = HORIZONTAL; setPadding(0, dpi(4f), 0, dpi(2f)) }
    private val wheelViews = WHEEL_NAMES.mapIndexed { w, name ->
        ColorWheel(context, name).apply {
            set(this@LookPanel.values[4 + 3 * w], this@LookPanel.values[5 + 3 * w], this@LookPanel.values[6 + 3 * w])
            onChange = { x, y, level ->
                this@LookPanel.values[4 + 3 * w] = x
                this@LookPanel.values[5 + 3 * w] = y
                this@LookPanel.values[6 + 3 * w] = level
                this@LookPanel.onChange?.invoke(this@LookPanel.values.copyOf())
            }
        }
    }
    private val tabs = listOf("Sliders", "Wheels").mapIndexed { i, t ->
        TextView(context).apply {
            text = t; textSize = 12f; typeface = Look.SANS; gravity = Gravity.CENTER
            setPadding(dpi(11f), 0, dpi(11f), 0)
            minHeight = dpi(28f)
            setOnClickListener { showTab(i == 1) }
        }
    }

    // (`i`: the slider's row)
    private fun shown(i: Int) = values[ranges[i].third].let { v ->
        if (i == 0) String.format(Locale.US, if (v == 0) "0 EV" else "%+.1f EV", v / 10f) else if (v == 0) "0" else String.format(Locale.US, "%+d", v)
    }

    private fun set(i: Int, v: Int, bar: Boolean) {
        values[ranges[i].third] = v
        rows[i].second.text = shown(i)
        if (bar) rows[i].third.progress = v + ranges[i].second
    }

    // The sliders' columns side by side, or the second under the first
    private fun sideBySide(two: Boolean) {
        val want = if (two) HORIZONTAL else VERTICAL
        if (sliders.orientation == want && sliders.childCount == 2) return
        sliders.orientation = want
        columns.forEachIndexed { i, c ->
            c.layoutParams = (if (two) LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
                else LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)).apply {
                if (two && i == 1) marginStart = dpi(14f)
            }
        }
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        sideBySide(MeasureSpec.getSize(widthMeasureSpec) >= dpi(520f))
        super.onMeasure(widthMeasureSpec, heightMeasureSpec)
    }

    private fun showTab(w: Boolean) {
        wheels = w
        tabs.forEachIndexed { i, t ->
            val on = (i == 1) == w
            t.setTextColor(if (on) Look.ON_TEXT else Look.TEXT)
            t.background = panelDrawable(t, 14f, if (on) Look.ON else Look.PANEL)
        }
        sliders.visibility = if (w) GONE else VISIBLE
        wheelBox.visibility = if (w) VISIBLE else GONE
        onTab?.invoke(w)
    }

    init {
        orientation = VERTICAL
        background = panelDrawable(this, 14f, 0xD9101214.toInt())
        setPadding(dpi(14f), dpi(6f), dpi(8f), dpi(6f))
        val head = LinearLayout(context).apply { orientation = HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        head.addView(TextView(context).apply {
            text = "Look"; textSize = 13f; typeface = Look.SANS_BOLD; setTextColor(Look.TEXT)
        }, LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        for (t in tabs) head.addView(t, LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginEnd = dpi(4f) })
        head.addView(TextView(context).apply {   // (a balloon as the tabs')
            text = "Reset"; textSize = 12f; typeface = Look.SANS; gravity = Gravity.CENTER; setTextColor(Look.TEXT)
            setPadding(dpi(11f), 0, dpi(11f), 0)
            minHeight = dpi(28f)
            background = panelDrawable(this, 14f, Look.PANEL)
            setOnClickListener {   // (the tab shown: its values)
                val part = if (wheels) (4 until 16).toList() else ranges.map { it.third }
                if (part.any { this@LookPanel.values[it] != 0 }) {
                    if (wheels) {
                        for (i in part) this@LookPanel.values[i] = 0
                        for (v in wheelViews) v.set(0, 0, 0)
                    } else for (i in ranges.indices) set(i, 0, true)
                    onChange?.invoke(this@LookPanel.values.copyOf())
                }
            }
        }, LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginStart = dpi(4f); marginEnd = dpi(6f) })
        head.addView(IconButton(context, Glyph.CLOSE, 26f).apply { setOnClickListener { onClose?.invoke() } })
        addView(head)
        for ((i, row) in rows.withIndex()) {
            val (line, value, bar) = row
            val span = ranges[i].second
            bar.progressDrawable = CentreTrack(context)
            bar.max = 2 * span
            val at = ranges[i].third
            set(i, values[at].coerceIn(-span, span), true)
            bar.setOnSeekBarChangeListener(object : android.widget.SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(b: android.widget.SeekBar, p: Int, user: Boolean) {
                    if (!user || p - span == this@LookPanel.values[at]) return
                    set(i, p - span, false)
                    onChange?.invoke(this@LookPanel.values.copyOf())
                }
                override fun onStartTrackingTouch(b: android.widget.SeekBar) {}
                override fun onStopTrackingTouch(b: android.widget.SeekBar) {}
            })
            // (a tap on the value, a double tap on the slider: back to 0)
            fun zero() { if (this@LookPanel.values[at] != 0) { set(i, 0, true); onChange?.invoke(this@LookPanel.values.copyOf()) } }
            value.setOnClickListener { zero() }
            bar.resetOnDoubleTap { zero() }
            columns[i / 4].addView(line)
        }
        for (c in columns) sliders.addView(c)
        sideBySide(true)
        addView(sliders)
        for (v in wheelViews) wheelBox.addView(v, LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        addView(wheelBox)
        showTab(wheelsFirst)
        // (dragged by what's left: the title, the names, the card's edge; the point under the
        // finger stays under it)
        val slop = android.view.ViewConfiguration.get(context).scaledTouchSlop
        var downX = 0f
        var downY = 0f
        var dragging = false
        setOnTouchListener { _, e ->
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> { downX = e.x; downY = e.y; dragging = false }
                MotionEvent.ACTION_MOVE -> {
                    if (!dragging && kotlin.math.hypot(e.x - downX, e.y - downY) > slop) {
                        dragging = true
                        parent?.requestDisallowInterceptTouchEvent(true)
                    }
                    if (dragging) onDrag?.invoke(e.x - downX, e.y - downY)
                }
            }
            true
        }
    }

    companion object {
        const val LOOK_VALUES = 20
        val WHEEL_NAMES = listOf("Lift", "Gamma", "Gain", "Offset")

        // The wheels' and the tones' values (LookPanel's 4 .. 19) as the native grade: lift, gamma's
        // power, gain, offset, each R, G, B; then blacks, whites, shadows, highlights (-1 .. 1). A puck's colour: its direction a hue (clockwise from the top: red,
        // yellow, green, cyan, blue, magenta, as the disc shows them), its distance how much; each
        // channel by the cosine to its hue (the three sum to 0: the level kept), the level to all
        fun grade(v: IntArray): FloatArray {
            val out = FloatArray(16)
            for (w in 0 until 4) {
                val x = v[4 + 3 * w] / 100.0
                val y = v[5 + 3 * w] / 100.0
                val level = v[6 + 3 * w] / 100.0
                val r = minOf(1.0, kotlin.math.hypot(x, y))
                val hue = kotlin.math.atan2(x, -y)   // (clockwise from the top)
                for (c in 0 until 3) {
                    val d = r * kotlin.math.cos(hue - c * 2 * Math.PI / 3)
                    out[3 * w + c] = when (w) {
                        0 -> 0.25 * level + 0.2 * d                          // lift: the black's value
                        1 -> Math.pow(2.0, -(0.8 * level + 0.5 * d))         // gamma: a power (under 1: brighter)
                        2 -> Math.pow(2.0, level + 0.5 * d)                  // gain: the white's, ±1 stop
                        else -> 0.2 * level + 0.1 * d                        // offset: added
                    }.toFloat()
                }
            }
            for (t in 0 until 4) out[12 + t] = v[16 + t] / 100f   // (the tones: blacks, whites, shadows, highlights)
            return out
        }
    }
}

// A colour wheel (the look's): its name; a disc of the hues (red at the top, clockwise to yellow,
// green, cyan, blue, magenta; grey in the middle), a puck dragged on it (as far as the finger goes,
// from where it was: no jump as it's touched; within the disc); its level on a slider under it.
// A double tap on the disc: the puck back to the middle; on the slider: the level to 0.
class ColorWheel(context: Context, name: String) : LinearLayout(context) {
    var onChange: ((Int, Int, Int) -> Unit)? = null
    private var puckX = 0
    private var puckY = 0
    private var level = 0
    private val disc = Disc(context)
    private val bar = android.widget.SeekBar(context).apply {
        progressDrawable = CentreTrack(context)
        thumbTintList = android.content.res.ColorStateList.valueOf(0xFFFFFFFF.toInt())
        max = 200
        setPadding(dpi(10f), 0, dpi(10f), 0)
    }
    private val label = TextView(context).apply {
        text = name; textSize = 11.5f; typeface = Look.SANS; setTextColor(Look.TEXT); gravity = Gravity.CENTER
    }
    private val value = TextView(context).apply {
        textSize = 10.5f; typeface = Look.SANS; fontFeatureSettings = "tnum"; setTextColor(Look.DIM); gravity = Gravity.CENTER
    }

    init {
        orientation = VERTICAL
        gravity = Gravity.CENTER_HORIZONTAL
        addView(label)
        addView(disc, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
        addView(bar, LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dpi(30f)))
        addView(value)
        bar.setOnSeekBarChangeListener(object : android.widget.SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(b: android.widget.SeekBar, p: Int, user: Boolean) {
                if (!user || p - 100 == level) return
                level = p - 100
                show()
                onChange?.invoke(puckX, puckY, level)
            }
            override fun onStartTrackingTouch(b: android.widget.SeekBar) {}
            override fun onStopTrackingTouch(b: android.widget.SeekBar) {}
        })
        bar.resetOnDoubleTap { if (level != 0) { level = 0; bar.progress = 100; show(); onChange?.invoke(puckX, puckY, level) } }
        value.setOnClickListener { if (level != 0) { level = 0; bar.progress = 100; show(); onChange?.invoke(puckX, puckY, level) } }
    }

    fun set(px: Int, py: Int, l: Int) {
        puckX = px.coerceIn(-100, 100); puckY = py.coerceIn(-100, 100); level = l.coerceIn(-100, 100)
        bar.progress = level + 100
        show()
    }

    private fun show() {
        value.text = if (level == 0) "0" else String.format(Locale.US, "%+d", level)
        disc.invalidate()
    }

    private inner class Disc(context: Context) : View(context) {
        private val hues = Paint(Paint.ANTI_ALIAS_FLAG)
        private val grey = Paint(Paint.ANTI_ALIAS_FLAG)
        private val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; color = 0x66FFFFFF; strokeWidth = dp(1f) }
        private val mark = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x99FFFFFF.toInt(); strokeWidth = dp(1f) }
        private val puck = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; color = 0xFFFFFFFF.toInt(); strokeWidth = dp(2f) }
        private val slop = android.view.ViewConfiguration.get(context).scaledTouchSlop
        private var lastX = 0f
        private var lastY = 0f
        private var fx = 0f   // (the puck as the finger has it: fractions, unrounded)
        private var fy = 0f
        private val taps = android.view.GestureDetector(context, object : android.view.GestureDetector.SimpleOnGestureListener() {
            override fun onDoubleTap(e: MotionEvent): Boolean {
                if (puckX != 0 || puckY != 0) { puckX = 0; puckY = 0; show(); onChange?.invoke(puckX, puckY, level) }
                return true
            }
        })

        override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
            val w = MeasureSpec.getSize(widthMeasureSpec)
            val side = minOf(w, dpi(96f))
            setMeasuredDimension(w, side)
        }

        private fun radius() = minOf(width, height) / 2f - dp(4f)

        override fun onSizeChanged(w: Int, h: Int, ow: Int, oh: Int) {
            val cx = w / 2f
            val cy = h / 2f
            val colors = intArrayOf(0xFFE04848.toInt(), 0xFFE0D048.toInt(), 0xFF48C048.toInt(), 0xFF48C8D8.toInt(),
                0xFF4868E0.toInt(), 0xFFD048D0.toInt(), 0xFFE04848.toInt())
            hues.shader = android.graphics.SweepGradient(cx, cy, colors, null).apply {
                setLocalMatrix(android.graphics.Matrix().apply { setRotate(-90f, cx, cy) })   // (red at the top)
            }
            val r = maxOf(1f, radius())
            grey.shader = android.graphics.RadialGradient(cx, cy, r, intArrayOf(0xFF606060.toInt(), 0x00606060), null,
                android.graphics.Shader.TileMode.CLAMP)
        }

        override fun onDraw(c: Canvas) {
            val cx = width / 2f
            val cy = height / 2f
            val r = radius()
            hues.alpha = 0xB0
            c.drawCircle(cx, cy, r, hues)
            c.drawCircle(cx, cy, r, grey)
            c.drawCircle(cx, cy, r, ring)
            c.drawLine(cx - dp(4f), cy, cx + dp(4f), cy, mark)
            c.drawLine(cx, cy - dp(4f), cx, cy + dp(4f), mark)
            val px = cx + puckX / 100f * r
            val py = cy + puckY / 100f * r
            if (puckX != 0 || puckY != 0) c.drawLine(cx, cy, px, py, mark)
            c.drawCircle(px, py, dp(6f), puck)
        }

        override fun onTouchEvent(e: MotionEvent): Boolean {
            taps.onTouchEvent(e)
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    lastX = e.x; lastY = e.y; fx = puckX / 100f; fy = puckY / 100f
                    parent?.requestDisallowInterceptTouchEvent(true)
                }
                MotionEvent.ACTION_MOVE -> {
                    val r = maxOf(1f, radius())
                    fx += (e.x - lastX) / r
                    fy += (e.y - lastY) / r
                    lastX = e.x; lastY = e.y
                    val d = kotlin.math.hypot(fx, fy)
                    if (d > 1) { fx /= d; fy /= d }
                    val nx = (fx * 100).roundToInt()
                    val ny = (fy * 100).roundToInt()
                    if (nx != puckX || ny != puckY) { puckX = nx; puckY = ny; show(); onChange?.invoke(puckX, puckY, level) }
                }
            }
            return true
        }
    }
}
