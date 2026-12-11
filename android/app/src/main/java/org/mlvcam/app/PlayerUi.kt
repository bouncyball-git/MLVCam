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

enum class Glyph { CLOSE, START, BACK, FORWARD, END, LOOP, PREV, NEXT, INFO, SCOPE }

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

// The sound: its level, L on top and R below (-60 to 0 dBFS, green, amber past -12, red past
// -3, the peak held 1.5 s; as recorded, whatever the volume), and between them the volume, a
// slider (0..1: dragged or tapped along). `source`: {channels (0: none), dB L, dB R}, the peaks
// since its last call, read each screen frame while shown
class SoundStrip(context: Context) : View(context) {
    var source: (() -> DoubleArray)? = null
    var value = 1f
        set(v) { val c = v.coerceIn(0f, 1f); if (field != c) { field = c; invalidate() } }
    var onChange: ((Float) -> Unit)? = null
    var muted = false
        set(v) { if (field != v) { field = v; invalidate() } }
    private var channels = 2
    private val level = doubleArrayOf(-60.0, -60.0)
    private val hold = doubleArrayOf(-60.0, -60.0)
    private val holdUntil = longArrayOf(0, 0)
    private var lastNs = 0L
    private val bar = Paint()
    private val trackPaint = Paint().apply { color = 0x26FFFFFF }
    private val mark = Paint().apply { color = 0x40000000 }
    private val label = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.DIM; textSize = dp(8f); typeface = Look.SANS; textAlign = Paint.Align.CENTER }
    private val track = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x40FFFFFF }
    private val filled = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.TEXT }
    private val handle = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFFFFFFF.toInt(); setShadowLayer(dp(2f), 0f, dp(1f), 0x80000000.toInt()) }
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

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) =
        setMeasuredDimension(MeasureSpec.getSize(widthMeasureSpec), dpi(34f))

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
        val dt = if (lastNs == 0L) 0.0 else (now - lastNs) / 1e9
        lastNs = now
        if (v[0] > 0) channels = v[0].toInt()
        for (c in 0..1) {
            val peak = if (v[0] > 0) v[1 + c].coerceIn(-60.0, 0.0) else -60.0
            level[c] = maxOf(peak, level[c] - 24 * dt)
            if (peak >= hold[c] || now > holdUntil[c]) {
                if (peak >= hold[c]) holdUntil[c] = now + 1_500_000_000L
                hold[c] = if (peak >= hold[c]) peak else maxOf(level[c], hold[c] - 24 * dt)
            }
        }
        invalidate()
    }

    private val lx get() = dp(9f)              // (the channels' letters)
    private val x0 get() = lx + dp(3f)
    private val x1 get() = width - dp(7f)      // (the handle's room at the right)

    override fun onDraw(c: Canvas) {
        val h = height.toFloat()
        val bh = dp(4f)
        fun x(db: Double) = (x0 + (x1 - x0) * ((db + 60) / 60).coerceIn(0.0, 1.0)).toFloat()
        // the meters, L at the top, R at the bottom (one sound: both the same)
        for (k in 0..1) {
            val y = if (k == 0) dp(2f) else h - dp(2f) - bh
            val ch = if (channels >= 2) k else 0
            c.drawRect(x0, y, x1, y + bh, trackPaint)
            val d = level[ch]
            bar.color = if (d > -3) Look.REC else if (d > -12) Look.WARN else Look.GOOD
            c.drawRect(x0, y, x(d), y + bh, bar)
            for (db in listOf(-6.0, -12.0, -20.0, -40.0)) c.drawRect(x(db) - dp(0.5f), y, x(db) + dp(0.5f), y + bh, mark)
            bar.color = if (hold[ch] > -3) Look.REC else Look.TEXT
            if (hold[ch] > -59) c.drawRect(x(hold[ch]) - dp(1f), y, x(hold[ch]) + dp(1f), y + bh, bar)
            c.drawText(if (channels < 2) "♪" else if (k == 0) "L" else "R", lx / 2, y + bh / 2 + label.textSize / 3, label)
        }
        // the volume between them
        val cy = h / 2
        val th = dp(3f)
        val hx = x0 + (x1 - x0) * value
        c.drawRoundRect(RectF(x0, cy - th / 2, x1, cy + th / 2), th, th, track)
        filled.alpha = if (muted) 0x59 else 0xF2
        c.drawRoundRect(RectF(x0, cy - th / 2, hx, cy + th / 2), th, th, filled)
        handle.alpha = if (muted) 0x99 else 0xFF
        c.drawCircle(hx, cy, dp(6.5f), handle)
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (!isEnabled) return false
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> parent?.requestDisallowInterceptTouchEvent(true)
            MotionEvent.ACTION_MOVE, MotionEvent.ACTION_UP -> {}
            else -> return true
        }
        value = (e.x - x0) / (x1 - x0)
        onChange?.invoke(value)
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
