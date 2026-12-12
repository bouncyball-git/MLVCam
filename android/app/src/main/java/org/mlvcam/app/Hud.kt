// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The camera screen's controls: one layer over the preview, upright as the phone is held. The
// activity stays portrait (the preview and the camera session never restart, a recording goes on
// through a turn): this layer alone turns, laid out for portrait or landscape.
//
// A cinema camera's screen: the picture first, little over it. The toolbar across the top says
// what's set and records (each part of it a control: a tap opens its choices in a drop-down under
// it, inside the layer: a Spinner's popup wouldn't turn); on the right (portrait: at the bottom)
// the dial, the lens's distance on its ring and the record button at its centre; the sound's
// meter. The settings' Pills and Toggles hold the choices; they aren't on the screen.
package org.mlvcam.app

import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RadialGradient
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.text.SpannableStringBuilder
import android.text.Spanned
import android.text.style.ForegroundColorSpan
import android.util.AttributeSet
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.CheckBox
import android.widget.LinearLayout
import android.widget.TextView
import kotlin.math.abs
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sin

object Look {
    const val PANEL = 0x59000000             // thin glass: black, ~35%
    const val EDGE = 0x38FFFFFF              // a hairline edge
    const val TEXT = 0xF2FFFFFF.toInt()
    const val DIM = 0x99FFFFFF.toInt()
    const val FAINT = 0x66FFFFFF
    const val ON = 0xE6FFFFFF.toInt()        // a chosen chip
    const val ON_TEXT = 0xFF101214.toInt()
    const val REC = 0xFFFF3B30.toInt()
    const val WARN = 0xFFFFB300.toInt()
    const val GOOD = 0xFF4CDB4C.toInt()
    val SANS: Typeface = Typeface.create("sans-serif-condensed", Typeface.NORMAL)
    val SANS_BOLD: Typeface = Typeface.create("sans-serif-condensed", Typeface.BOLD)
}

// The rotation lock (the status's Rotate balloon) for the app's other screens (the help, the
// player): held as the camera's controls are while it's on; else `free`, their own way
fun android.app.Activity.holdTurn(free: Int) {
    val p = getSharedPreferences("mlvcam", Context.MODE_PRIVATE)
    requestedOrientation = if (!p.getBoolean("turnLock", Defaults.TURN_LOCK)) free else when (p.getInt("turnLocked", Defaults.TURN_LOCKED)) {
        -90 -> android.content.pm.ActivityInfo.SCREEN_ORIENTATION_REVERSE_LANDSCAPE   // (the phone's top to the right)
        90 -> android.content.pm.ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE            // (its top to the left)
        else -> android.content.pm.ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
    }
}

fun View.dp(v: Float) = v * resources.displayMetrics.density
fun View.dpi(v: Float) = dp(v).roundToInt()

fun panelDrawable(v: View, radius: Float, fill: Int = Look.PANEL, edge: Int = Look.EDGE): GradientDrawable =
    GradientDrawable().apply {
        setColor(fill)
        cornerRadius = v.dp(radius)
        setStroke(max(1, v.dpi(0.75f)), edge)
    }

// small text on glass, as the pills have it
private fun TextView.pillText() {
    textSize = 10.5f
    typeface = Look.SANS
    letterSpacing = 0.04f
    gravity = Gravity.CENTER
    isSingleLine = true
    includeFontPadding = false
    setPadding(dpi(10f), 0, dpi(10f), 0)
    minHeight = dpi(28f)
    minimumHeight = dpi(28f)
}

// A choice: "LABEL [value]" on a pill; a tap opens its choices in the layer
class Pill(context: Context, val label: String) : TextView(context) {
    var items: List<String> = emptyList()
        set(v) {
            field = v
            widest = (v.ifEmpty { listOf("–") }).maxOf { paint.measureText("$label [$it]") }.let { kotlin.math.ceil(it).toInt() } +
                paddingLeft + paddingRight
            refresh()
        }
    var selection = -1
        private set
    // (choices marked amber in the drop-down: the formats, rates and codecs faster than the storage)
    var warned: Set<Int> = emptySet()
    var onSelect: ((Int) -> Unit)? = null
    var opener: ((Pill) -> Unit)? = null
    // things to do with a choice (none: an empty list), shown under its drop-down while that
    // choice is at the wheel's centre, and what does them
    var actions: (Int) -> List<String> = { emptyList() }
    var onAction: ((Int) -> Unit)? = null
    // (the chosen one tapped again at the wheel's centre, which closes it)
    var onChosenTap: ((Int) -> Unit)? = null
    // its width with its longest choice (what the layer keeps room for, as it changes)
    var widest = 0
        private set

    init {
        pillText()
        background = panelDrawable(this, 14f)
        setOnClickListener { if (isEnabled && items.isNotEmpty()) opener?.invoke(this) }
        refresh()
    }

    // (from code: no onSelect, as the activity sets its own state)
    fun setSelection(i: Int) { selection = i; refresh() }

    fun choose(i: Int) {
        if (i == selection) return
        selection = i
        refresh()
        onSelect?.invoke(i)
    }

    private fun refresh() {
        val s = SpannableStringBuilder("$label [")
        s.setSpan(ForegroundColorSpan(Look.DIM), 0, s.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        val at = s.length
        s.append(items.getOrNull(selection) ?: "–")
        s.setSpan(ForegroundColorSpan(Look.TEXT), at, s.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        val end = s.length
        s.append("]")
        s.setSpan(ForegroundColorSpan(Look.DIM), end, s.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        text = s
    }

    override fun setEnabled(enabled: Boolean) {
        super.setEnabled(enabled)
        alpha = if (enabled) 1f else 0.4f
    }
}

// On or off: a pill with a light, green when on (a CheckBox: isChecked and its listener as before)
class Toggle(context: Context, val label: String) : CheckBox(context) {
    init {
        buttonDrawable = null
        pillText()
        background = panelDrawable(this, 14f)
        refresh()
    }

    override fun setChecked(checked: Boolean) {
        super.setChecked(checked)
        refresh()
    }

    private fun refresh() {
        @Suppress("SENSELESS_COMPARISON") if (label == null) return   // (CheckBox's constructor sets it first)
        val s = SpannableStringBuilder("● ")
        s.setSpan(ForegroundColorSpan(if (isChecked) Look.GOOD else Look.FAINT), 0, 1, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        val at = s.length
        s.append(label)
        s.setSpan(ForegroundColorSpan(if (isChecked) Look.TEXT else Look.DIM), at, s.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        text = s
    }

    override fun setEnabled(enabled: Boolean) {
        super.setEnabled(enabled)
        alpha = if (enabled) 1f else 0.4f
    }
}

// The dial: an arch, a band half a ring round with rounded ends, open to the screen's edge (the
// right one in landscape, the bottom one in portrait), the record button at its centre; the lens's
// distance along the band (the activity's MF scale, 0 .. max: closest at `from`, ∞ at `to`, screen
// degrees clockwise from the right), the distance itself at the marker. Dragged along the band in
// MF (enabled); else it shows where AF has the lens. The layer places it and gives it its shape.
class FocusScale(context: Context) : View(context) {
    val max = 1000
    var progress = 0
        set(v) { field = v.coerceIn(0, max); invalidate() }
    var ticks: List<Pair<Int, String>> = emptyList()   // (progress, label)
        set(v) { field = v; invalidate() }
    var valueText = ""
        set(v) { if (v != field) { field = v; invalidate() } }
    var valueColor = Look.TEXT
        set(v) { if (v != field) { field = v; invalidate() } }
    var onChange: ((Int) -> Unit)? = null   // (dragged)
    var onRelease: (() -> Unit)? = null
    // the focus marks (bar positions): small red circles inside the arch; a tap: `onMark` (the
    // pull to it), a long press: `onMarkHeld` (cleared); `target`: the one pulled to (-1: none)
    var marks: List<Int> = emptyList()
        set(v) { field = v; invalidate() }
    var target = -1
        set(v) { if (v != field) { field = v; invalidate() } }
    var onMark: ((Int) -> Unit)? = null
    var onMarkHeld: ((Int) -> Unit)? = null
    private var pressedMark = -1
    private var markTouch = false   // (a touch begun on a mark: all of it the mark's, never the bar's)
    private var markDownX = 0f
    private var markDownY = 0f
    private val markHeld = Runnable {
        val i = pressedMark
        pressedMark = -1
        if (i in marks.indices) {
            performHapticFeedback(android.view.HapticFeedbackConstants.LONG_PRESS)
            onMarkHeld?.invoke(i)
        }
    }
    private val markR get() = dp(6f)
    private fun markAt(i: Int) = at(angleOf(marks[i]), inner - dp(11f))

    override fun setEnabled(enabled: Boolean) {
        val was = isEnabled
        super.setEnabled(enabled)
        if (was != enabled) (parent as? View)?.requestLayout()
    }

    // (the layer's: the centre in this view, the band's radii, the arch's span and the scale's)
    private var cx = 0f
    private var cy = 0f
    private var outer = 0f
    private var inner = 0f
    private var archFrom = 90.0
    private var archTo = 270.0
    var from = 96.0
        private set
    var to = 264.0
        private set
    fun shape(cx: Float, cy: Float, outer: Float, inner: Float, archFrom: Double, archTo: Double, from: Double, to: Double) {
        this.cx = cx; this.cy = cy; this.outer = outer; this.inner = inner
        this.archFrom = archFrom; this.archTo = archTo; this.from = from; this.to = to
        bandPath = null
        invalidate()
    }

    private val fill = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x40FFFFFF; style = Paint.Style.FILL }
    private val shade = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x33000000; style = Paint.Style.FILL }
    private val edge = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x59FFFFFF; style = Paint.Style.STROKE; strokeWidth = dp(1f) }
    private val tick = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.TEXT; strokeWidth = dp(1.25f) }
    private val minor = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x99FFFFFF.toInt(); strokeWidth = dp(0.75f) }
    private val mark = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.REC; strokeWidth = dp(3f); strokeCap = Paint.Cap.ROUND }
    private val label = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.TEXT; textSize = dp(10f); typeface = Look.SANS; textAlign = Paint.Align.CENTER }
    private val value = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = dp(12f); typeface = Look.SANS_BOLD; textAlign = Paint.Align.CENTER }
    private val markFill = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.REC }
    private val markEdge = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = dp(1.25f) }
    private var bandPath: android.graphics.Path? = null

    private fun angleOf(p: Int) = from + (to - from) * p / max
    private fun at(deg: Double, r: Float): Pair<Float, Float> {
        val a = Math.toRadians(deg)
        return Pair(cx + cos(a).toFloat() * r, cy + sin(a).toFloat() * r)
    }
    private fun line(c: Canvas, deg: Double, r0: Float, r1: Float, p: Paint) {
        val (x0, y0) = at(deg, r0)
        val (x1, y1) = at(deg, r1)
        c.drawLine(x0, y0, x1, y1, p)
    }
    private fun text(c: Canvas, t: String, deg: Double, r: Float, p: Paint) {
        val (x, y) = at(deg, r)
        c.drawText(t, x, y + p.textSize / 3, p)
    }

    // the band: the arch's middle line stroked as wide as the band, its ends round
    private fun band(): android.graphics.Path {
        bandPath?.let { return it }
        val mid = (outer + inner) / 2
        val arc = android.graphics.Path().apply {
            addArc(RectF(cx - mid, cy - mid, cx + mid, cy + mid), archFrom.toFloat(), (archTo - archFrom).toFloat())
        }
        val out = android.graphics.Path()
        Paint().apply { style = Paint.Style.STROKE; strokeWidth = outer - inner; strokeCap = Paint.Cap.ROUND }.getFillPath(arc, out)
        bandPath = out
        return out
    }

    override fun onDraw(c: Canvas) {
        if (outer <= 0) return
        val b = band()
        c.drawPath(b, shade)
        c.drawPath(b, fill)
        c.drawPath(b, edge)
        val w = outer - inner
        // fine ticks along the band's outer edge, the marked ones longer, their labels in the band
        // (but where another one is, or the distance)
        val now = angleOf(progress)
        val n = 60
        for (k in 0..n) line(c, from + (to - from) * k / n, outer - dp(7f), outer - dp(2f), minor)
        val taken = mutableListOf<RectF>()
        fun box(t: String, deg: Double, rr: Float, p: Paint): RectF {
            val (x, y) = at(deg, rr)
            val hw = p.measureText(t) / 2 + dp(2f)
            val hh = p.textSize / 2 + dp(1f)
            return RectF(x - hw, y - hh, x + hw, y + hh)
        }
        val labelR = inner + w * 0.38f
        // (the distance beside the marker, on the side toward the arch's middle)
        val off = Math.toDegrees(((value.measureText(valueText) / 2 + dp(6f)) / labelR).toDouble())
        val valueAt = if (now < (from + to) / 2) now + off else now - off
        taken.add(box(valueText, valueAt, labelR, value))
        for ((p, t) in ticks) {
            val a = angleOf(p)
            line(c, a, outer - dp(13f), outer - dp(2f), tick)
            val bx = box(t, a, labelR, label)
            if (taken.none { RectF.intersects(it, bx) }) {
                taken.add(bx)
                text(c, t, a, labelR, label)
            }
        }
        line(c, now, inner + dp(3f), outer - dp(1f), mark)
        for (i in marks.indices) {
            val (x, y) = markAt(i)
            markEdge.color = if (i == target) 0xFFFFFFFF.toInt() else 0x99000000.toInt()
            c.drawCircle(x, y, markR, markFill)
            c.drawCircle(x, y, markR + (if (i == target) dp(2f) else 0f), markEdge)
        }
        value.color = if (isEnabled) valueColor else Look.DIM
        text(c, valueText, valueAt, labelR, value)
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (!isEnabled || outer <= 0) return false
        // a mark: a tap or a long press
        if (e.actionMasked == MotionEvent.ACTION_DOWN) {
            pressedMark = marks.indices.minByOrNull { val (x, y) = markAt(it); hypot(e.x - x, e.y - y) }
                ?.takeIf { val (x, y) = markAt(it); hypot(e.x - x, e.y - y) < dp(18f) } ?: -1
            markTouch = pressedMark >= 0
            if (markTouch) {
                markDownX = e.x
                markDownY = e.y
                parent?.requestDisallowInterceptTouchEvent(true)
                postDelayed(markHeld, android.view.ViewConfiguration.getLongPressTimeout().toLong())
                return true
            }
        } else if (markTouch) {
            when (e.actionMasked) {
                MotionEvent.ACTION_MOVE -> if (pressedMark >= 0 && hypot(e.x - markDownX, e.y - markDownY) > dp(12f)) {
                    removeCallbacks(markHeld)
                    pressedMark = -1
                }
                MotionEvent.ACTION_UP -> {
                    removeCallbacks(markHeld)
                    val i = pressedMark
                    pressedMark = -1
                    markTouch = false
                    if (i in marks.indices) {
                        performHapticFeedback(android.view.HapticFeedbackConstants.VIRTUAL_KEY)
                        onMark?.invoke(i)
                    }
                }
                MotionEvent.ACTION_CANCEL -> { removeCallbacks(markHeld); pressedMark = -1; markTouch = false }
            }
            return true
        }
        val dx = e.x - cx
        val dy = e.y - cy
        var deg = Math.toDegrees(atan2(dy.toDouble(), dx.toDouble()))
        // (as the arch goes: 90 .. 270 in landscape, 180 .. 360 in portrait)
        while (deg < archFrom - 60) deg += 360.0
        while (deg > archTo + 60) deg -= 360.0
        val r = hypot(dx, dy)
        if (e.actionMasked == MotionEvent.ACTION_DOWN && (r < inner - dp(10f) || r > outer + dp(14f) || deg < archFrom - 8 || deg > archTo + 8)) return false
        val p = ((deg.coerceIn(from, to) - from) / (to - from) * max).roundToInt()
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE -> {
                parent?.requestDisallowInterceptTouchEvent(true)
                progress = p
                onChange?.invoke(progress)
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> onRelease?.invoke()
        }
        return true
    }
}

// The record button: at rest a pale red disc in a dark ring, "REC" on it; recording (activated) the
// disc bright, a white square on it, a red glow breathing around it
class RecordButton(context: Context) : View(context) {
    private val glow = Paint(Paint.ANTI_ALIAS_FLAG)
    private val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x8C000000.toInt() }
    private val rim = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x40FFFFFF; style = Paint.Style.STROKE; strokeWidth = dp(1f) }
    private val pale = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x73C8463C }
    private val disc = Paint(Paint.ANTI_ALIAS_FLAG)
    private val line = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeWidth = dp(1.5f) }
    private val white = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFFFFFFF.toInt() }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xD9FFFFFF.toInt(); textSize = dp(15f); typeface = Look.SANS_BOLD; textAlign = Paint.Align.CENTER; letterSpacing = 0.06f
    }

    // (recording, the buffer over half full: the storage behind; the glow and the ring amber)
    var warn = false
        set(v) { if (v != field) { field = v; invalidate() } }

    init {
        isClickable = true
        contentDescription = "record"
    }

    override fun onSizeChanged(w: Int, h: Int, ow: Int, oh: Int) {
        val r = min(w, h) / 2f
        glow.shader = RadialGradient(w / 2f, h / 2f, r, intArrayOf(0x00FF3B30, 0x00FF3B30, 0x99FF3B30.toInt(), 0x00FF3B30),
            floatArrayOf(0f, 0.62f, 0.78f, 1f), Shader.TileMode.CLAMP)
        val d = r * 0.66f
        disc.shader = RadialGradient(w / 2f, h / 2f - d * 0.35f, d * 1.3f, intArrayOf(0xFFFF5A4E.toInt(), 0xFFE0281E.toInt(), 0xFFB0140E.toInt()),
            floatArrayOf(0f, 0.6f, 1f), Shader.TileMode.CLAMP)
    }

    override fun setActivated(activated: Boolean) {
        super.setActivated(activated)
        invalidate()
    }

    override fun onDraw(c: Canvas) {
        val cx = width / 2f
        val cy = height / 2f
        val r = min(width, height) / 2f
        val d = r * 0.66f * (if (isPressed) 0.94f else 1f)
        if (isActivated) {
            // (the glow breathing: 1.6 s a breath)
            val t = (System.nanoTime() / 1_000_000L % 1600L) / 1600.0
            glow.alpha = (150 + 105 * (0.5 + 0.5 * sin(t * 2 * Math.PI))).toInt()
            glow.colorFilter = if (warn) android.graphics.PorterDuffColorFilter(Look.WARN, android.graphics.PorterDuff.Mode.SRC_IN) else null
            c.drawCircle(cx, cy, r, glow)
        }
        c.drawCircle(cx, cy, r * 0.8f, ring)
        c.drawCircle(cx, cy, r * 0.8f, rim)
        if (isActivated) {
            c.drawCircle(cx, cy, d, disc)
            line.color = if (warn) Look.WARN else 0xFFFF7A70.toInt()
            c.drawCircle(cx, cy, d - dp(3f), line)
            val s = d * 0.36f
            c.drawRoundRect(RectF(cx - s, cy - s, cx + s, cy + s), dp(3f), dp(3f), white)
            postInvalidateOnAnimation()
        } else {
            c.drawCircle(cx, cy, d, pale)
            line.color = 0x40FFFFFF
            c.drawCircle(cx, cy, d - dp(3f), line)
            c.drawText("REC", cx, cy + text.textSize / 3, text)
        }
    }

    override fun drawableStateChanged() {
        super.drawableStateChanged()
        invalidate()
    }
}

// The focus pull's settings: its time (from a mark's distance to another's) and how gently it
// starts and stops (ease in, ease out: the share of the time it speeds up, slows down)
class PullPanel(context: Context) : LinearLayout(context) {
    var done: (() -> Unit)? = null
    private var changed: ((Float, Int, Int) -> Unit)? = null
    private var seconds = 2f
    private var easeIn = 30
    private var easeOut = 30
    private val time = sliderRow(context, "Time")
    private val inRow = sliderRow(context, "Ease in")
    private val outRow = sliderRow(context, "Ease out")

    init {
        orientation = VERTICAL
        background = panelDrawable(this, 16f, 0xB3000000.toInt())
        setPadding(dpi(16f), dpi(12f), dpi(16f), dpi(8f))
        isClickable = true   // (a tap on it: not the scrim's)
        addView(panelTitle(context, "Focus pull"))
        for (r in listOf(time, inRow, outRow)) addView(r.first)
        addView(panelDone(context) { done?.invoke() })
        // time: 0.3 .. 10 s by 0.1; ease: 0 .. 100 % by 5
        time.third.max = 97
        inRow.third.max = 20
        outRow.third.max = 20
        time.third.setOnSeekBarChangeListener(listener { seconds = 0.3f + it * 0.1f })
        inRow.third.setOnSeekBarChangeListener(listener { easeIn = it * 5 })
        outRow.third.setOnSeekBarChangeListener(listener { easeOut = it * 5 })
        // (a double tap: the default, 2 s, 30 %)
        fun reset(bar: android.widget.SeekBar, to: Int) = bar.resetOnDoubleTap {
            bar.progress = to
            changed?.invoke(seconds, easeIn, easeOut)
        }
        reset(time.third, 17)
        reset(inRow.third, 6)
        reset(outRow.third, 6)
    }

    fun set(seconds: Float, easeIn: Int, easeOut: Int, changed: (Float, Int, Int) -> Unit) {
        this.changed = null
        this.seconds = seconds
        this.easeIn = easeIn
        this.easeOut = easeOut
        time.third.progress = ((seconds - 0.3f) / 0.1f).roundToInt().coerceIn(0, 97)
        inRow.third.progress = easeIn / 5
        outRow.third.progress = easeOut / 5
        show()
        this.changed = changed
    }

    private fun show() {
        time.second.text = String.format(java.util.Locale.US, "%.1f s", seconds)
        inRow.second.text = "$easeIn %"
        outRow.second.text = "$easeOut %"
    }

    private fun listener(set: (Int) -> Unit) = object : android.widget.SeekBar.OnSeekBarChangeListener {
        override fun onProgressChanged(b: android.widget.SeekBar, p: Int, user: Boolean) {
            set(p)
            show()
            if (user) changed?.invoke(seconds, easeIn, easeOut)
        }
        override fun onStartTrackingTouch(b: android.widget.SeekBar) {}
        override fun onStopTrackingTouch(b: android.widget.SeekBar) {}
    }

}

// (dp in pixels, from a context)
fun Context.dpx(v: Float) = (v * resources.displayMetrics.density).roundToInt()

// A panel's line: its name, its value, its slider
fun sliderRow(context: Context, name: String, labelDp: Float = 58f): Triple<LinearLayout, TextView, android.widget.SeekBar> {
    fun label(t: String, w: Float) = TextView(context).apply {
        text = t
        textSize = 11.5f
        typeface = Look.SANS
        fontFeatureSettings = "tnum"
        setTextColor(Look.TEXT)
        layoutParams = LinearLayout.LayoutParams(context.dpx(w), LinearLayout.LayoutParams.WRAP_CONTENT)
    }
    val value = label("", 48f).apply { gravity = Gravity.END }
    val bar = android.widget.SeekBar(context).apply {
        progressTintList = android.content.res.ColorStateList.valueOf(Look.REC)
        thumbTintList = android.content.res.ColorStateList.valueOf(0xFFFFFFFF.toInt())
        progressBackgroundTintList = android.content.res.ColorStateList.valueOf(0x66FFFFFF)
        layoutParams = LinearLayout.LayoutParams(0, context.dpx(36f), 1f)
    }
    val line = LinearLayout(context).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        addView(label(name, labelDp))
        addView(bar)
        addView(value)
    }
    return Triple(line, value, bar)
}

// A slider's double tap: back to its default (`reset`, as if moved there by hand); the slider's
// own touch kept (the reset after the second tap's own move)
fun android.widget.SeekBar.resetOnDoubleTap(reset: () -> Unit) {
    val taps = android.view.GestureDetector(context, object : android.view.GestureDetector.SimpleOnGestureListener() {
        override fun onDoubleTapEvent(e: MotionEvent): Boolean {
            if (e.actionMasked == MotionEvent.ACTION_UP) post { reset() }
            return false
        }
    })
    setOnTouchListener { _, e -> taps.onTouchEvent(e); false }
}

// A panel's title and its closing line
fun panelTitle(context: Context, t: String) = TextView(context).apply {
    text = t
    textSize = 13f
    typeface = Look.SANS_BOLD
    setTextColor(Look.TEXT)
    gravity = Gravity.CENTER
    setPadding(0, 0, 0, context.dpx(6f))
}

fun panelDone(context: Context, done: () -> Unit) = TextView(context).apply {
    text = "Done"
    textSize = 12.5f
    typeface = Look.SANS_BOLD
    setTextColor(Look.TEXT)
    gravity = Gravity.CENTER
    setPadding(0, context.dpx(10f), 0, context.dpx(6f))
    setOnClickListener { done() }
}

// A free crop's editing, a bar where the record buttons are (they are hidden meanwhile): the
// frame's shape kept (Free or a ratio), its size and data rate, Centre, Done
class CropBar(context: Context) : LinearLayout(context) {
    var onRatio: ((Float) -> Unit)? = null
    var onCentre: (() -> Unit)? = null
    var done: (() -> Unit)? = null
    private val ratios = listOf("Free" to 0f, "16:9" to 16f / 9, "1.85" to 1.85f, "2.39" to 2.39f, "4:3" to 4f / 3, "1:1" to 1f)
    private var ratio = 0f
    private val chips = ratios.map { (t, r) ->
        TextView(context).apply {
            text = t
            textSize = 11.5f
            gravity = Gravity.CENTER
            isSingleLine = true
            setPadding(0, dpi(7f), 0, dpi(7f))
            setOnClickListener { ratio = r; show(); onRatio?.invoke(r) }
        }
    }
    private val info = TextView(context).apply {
        textSize = 11.5f
        typeface = Look.SANS
        fontFeatureSettings = "tnum"
        setTextColor(Look.TEXT)
        gravity = Gravity.CENTER_VERTICAL
        isSingleLine = true
    }
    private fun action(t: String, act: () -> Unit) = TextView(context).apply {
        text = t
        textSize = 12.5f
        typeface = Look.SANS_BOLD
        setTextColor(Look.TEXT)
        gravity = Gravity.CENTER
        setPadding(dpi(12f), dpi(8f), dpi(12f), dpi(8f))
        setOnClickListener { act() }
    }

    init {
        orientation = VERTICAL
        background = panelDrawable(this, 16f, 0xB3000000.toInt())
        setPadding(dpi(10f), dpi(8f), dpi(10f), dpi(2f))
        isClickable = true
        val row = LinearLayout(context).apply { orientation = HORIZONTAL }
        for (c in chips) row.addView(c, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f).apply { setMargins(dpi(2f), 0, dpi(2f), 0) })
        addView(row)
        val line = LinearLayout(context).apply { orientation = HORIZONTAL; gravity = Gravity.CENTER_VERTICAL; setPadding(dpi(4f), dpi(2f), 0, 0) }
        line.addView(info, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f))
        line.addView(action("Centre") { onCentre?.invoke() })
        line.addView(action("Done") { done?.invoke() })
        addView(line)
    }

    fun set(r: Float) {
        ratio = r
        show()
    }

    fun setInfo(t: String) {
        if (info.text.toString() != t) info.text = t
    }

    private fun show() {
        chips.forEachIndexed { i, c ->
            val on = abs(ratios[i].second - ratio) < 0.001f
            c.typeface = if (on) Look.SANS_BOLD else Look.SANS
            c.setTextColor(if (on) Look.ON_TEXT else Look.TEXT)
            c.background = if (on) panelDrawable(c, 12f, Look.ON) else panelDrawable(c, 12f)
        }
    }
}

// Manual white balance's panel, in the record buttons' place (landscape: at the side; the picture
// seen meanwhile): the white's temperature (2000 to 10000 K by 50) and tint (Adobe's, -50 green to
// +50 magenta), its R and B gains (1 / its R/G, B/G), either pair setting the other; a tap on the
// picture measures something white or grey there (the box)
class WbPanel(context: Context) : LinearLayout(context) {
    var onTempTint: ((Int, Int) -> Unit)? = null   // (moved by the user)
    var onGains: ((Float, Float) -> Unit)? = null
    var done: (() -> Unit)? = null
    private var kelvin = 5600
    private var tint = 0
    private var gainR = 2f
    private var gainB = 1.5f
    private val title = panelTitle(context, "Manual white balance")
    private val temp = sliderRow(context, "Temp")
    private val tintRow = sliderRow(context, "Tint")
    private val rRow = sliderRow(context, "R gain")
    private val bRow = sliderRow(context, "B gain")
    private val note = TextView(context).apply {
        textSize = 11f
        typeface = Look.SANS
        fontFeatureSettings = "tnum"
        setTextColor(Look.TEXT)
        gravity = Gravity.CENTER
        setPadding(0, dpi(2f), 0, dpi(4f))
    }

    private fun listen(bar: android.widget.SeekBar, moved: (Int) -> Unit) =
        bar.setOnSeekBarChangeListener(object : android.widget.SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(b: android.widget.SeekBar, p: Int, user: Boolean) { if (user) moved(p) }
            override fun onStartTrackingTouch(b: android.widget.SeekBar) {}
            override fun onStopTrackingTouch(b: android.widget.SeekBar) {}
        })

    init {
        orientation = VERTICAL
        background = panelDrawable(this, 16f, 0xB3000000.toInt())
        setPadding(dpi(14f), dpi(10f), dpi(14f), dpi(2f))
        isClickable = true
        addView(title)
        temp.third.max = (10000 - 2000) / 50
        tintRow.third.max = 100
        rRow.third.max = 350   // (gains 0.50 to 4.00)
        bRow.third.max = 350
        listen(temp.third) { kelvin = 2000 + it * 50; show(); onTempTint?.invoke(kelvin, tint) }
        listen(tintRow.third) { tint = it - 50; show(); onTempTint?.invoke(kelvin, tint) }
        listen(rRow.third) { gainR = 0.5f + it / 100f; show(); onGains?.invoke(gainR, gainB) }
        listen(bRow.third) { gainB = 0.5f + it / 100f; show(); onGains?.invoke(gainR, gainB) }
        // (a tap on a value: daylight, no tint)
        temp.second.setOnClickListener { kelvin = 5600; show(); onTempTint?.invoke(kelvin, tint) }
        tintRow.second.setOnClickListener { tint = 0; show(); onTempTint?.invoke(kelvin, tint) }
        // (a double tap: the same; on a gain, daylight's gains: 5600 K, no tint)
        temp.third.resetOnDoubleTap { kelvin = 5600; show(); onTempTint?.invoke(kelvin, tint) }
        tintRow.third.resetOnDoubleTap { tint = 0; show(); onTempTint?.invoke(kelvin, tint) }
        for (bar in listOf(rRow.third, bRow.third)) bar.resetOnDoubleTap { kelvin = 5600; tint = 0; show(); onTempTint?.invoke(kelvin, tint) }
        for (r in listOf(temp.first, tintRow.first, rRow.first, bRow.first)) addView(r)
        addView(note)
        addView(panelDone(context) { done?.invoke() })
    }


    // (from the activity: no callbacks)
    fun setTempTint(k: Int, t: Int) {
        kelvin = k
        tint = t
        show()
    }

    fun setGains(r: Float, b: Float) {
        gainR = r
        gainB = b
        show()
    }

    fun setNote(t: String) { note.text = t }

    private fun show() {
        temp.third.progress = ((kelvin.coerceIn(2000, 10000) - 2000) / 50)
        temp.second.text = "$kelvin K"
        tintRow.third.progress = tint.coerceIn(-50, 50) + 50
        tintRow.second.text = when { tint > 0 -> "+$tint M"; tint < 0 -> "−${-tint} G"; else -> "0" }
        rRow.third.progress = ((gainR - 0.5f) * 100).roundToInt().coerceIn(0, 350)
        rRow.second.text = String.format(java.util.Locale.US, "%.2f×", gainR)
        bRow.third.progress = ((gainB - 0.5f) * 100).roundToInt().coerceIn(0, 350)
        bRow.second.text = String.format(java.util.Locale.US, "%.2f×", gainB)
    }
}

// The sound's settings, a small panel at the centre (a tap on the meter): the microphone
// unprocessed or as Google processes it (the latter alone where the phone has no unprocessed
// source), our gain on it
class SoundPanel(context: Context) : LinearLayout(context) {
    var done: (() -> Unit)? = null
    private var changed: ((Boolean, Float) -> Unit)? = null
    private var bitsChanged: ((Int) -> Unit)? = null
    private var bits = 24
    private val depth = LinearLayout(context).apply { orientation = HORIZONTAL; gravity = Gravity.CENTER; setPadding(0, dpi(6f), 0, 0) }
    private val depths = listOf(16, 24).map { b ->
        TextView(context).apply {
            text = "$b-bit"
            textSize = 11.5f
            gravity = Gravity.CENTER
            setPadding(dpi(12f), dpi(7f), dpi(12f), dpi(7f))
            setOnClickListener { pickBits(b) }
        }
    }
    private var processed = false
    private var gainDb = 0f
    private var canUnprocessed = true
    private var canSwitch = true
    private val modes = LinearLayout(context).apply { orientation = HORIZONTAL; gravity = Gravity.CENTER }
    private val choices = listOf("Unprocessed", "Google processed").mapIndexed { i, t ->
        TextView(context).apply {
            text = t
            textSize = 11.5f
            gravity = Gravity.CENTER
            setPadding(dpi(12f), dpi(7f), dpi(12f), dpi(7f))
            setOnClickListener { pick(i == 1) }
        }
    }
    // the microphone: the phone's, or one plugged in (USB, a headset's, a line in)
    private var external = false
    private var externalName: String? = null
    private var micChanged: ((Boolean) -> Unit)? = null
    private val mics = LinearLayout(context).apply { orientation = HORIZONTAL; gravity = Gravity.CENTER; setPadding(0, dpi(6f), 0, 0) }
    private val micChoices = listOf("Phone mic", "External mic").mapIndexed { i, t ->
        TextView(context).apply {
            text = t
            textSize = 11.5f
            gravity = Gravity.CENTER
            setPadding(dpi(12f), dpi(7f), dpi(12f), dpi(7f))
            setOnClickListener { pickMic(i == 1) }
        }
    }
    private val micNote = TextView(context).apply {
        textSize = 10f
        typeface = Look.SANS
        setTextColor(Look.DIM)
        gravity = Gravity.CENTER
        isSingleLine = true
        ellipsize = android.text.TextUtils.TruncateAt.END
        setPadding(0, dpi(3f), 0, 0)
    }
    // the camera's sounds (focus, still, start and stop, the white measured): on or off
    private var beeps = true
    private var beepsChanged: ((Boolean) -> Unit)? = null
    private val beepRow = LinearLayout(context).apply { orientation = HORIZONTAL; gravity = Gravity.CENTER; setPadding(0, dpi(8f), 0, 0) }
    private val beepChoices = listOf("Camera sounds", "Silent").mapIndexed { i, t ->
        TextView(context).apply {
            text = t
            textSize = 11.5f
            gravity = Gravity.CENTER
            setPadding(dpi(12f), dpi(7f), dpi(12f), dpi(7f))
            setOnClickListener { if (beeps != (i == 0)) { beeps = i == 0; show(); beepsChanged?.invoke(beeps) } }
        }
    }
    private val gain = sliderRow(context, "Gain")
    private val note = TextView(context).apply {
        textSize = 10f
        typeface = Look.SANS
        setTextColor(Look.DIM)
        gravity = Gravity.CENTER
        setPadding(0, dpi(4f), 0, 0)
    }

    init {
        orientation = VERTICAL
        background = panelDrawable(this, 16f, 0xB3000000.toInt())
        setPadding(dpi(16f), dpi(12f), dpi(16f), dpi(8f))
        isClickable = true
        addView(panelTitle(context, "Sound"))
        for (c in micChoices) mics.addView(c, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f).apply { setMargins(dpi(3f), 0, dpi(3f), 0) })
        mics.setPadding(0, 0, 0, 0)
        addView(mics)
        addView(micNote, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT).apply { bottomMargin = dpi(6f) })
        for (c in choices) modes.addView(c, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f).apply { setMargins(dpi(3f), 0, dpi(3f), 0) })
        addView(modes)
        for (c in depths) depth.addView(c, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f).apply { setMargins(dpi(3f), 0, dpi(3f), 0) })
        addView(depth)
        addView(gain.first)
        addView(note)
        for (c in beepChoices) beepRow.addView(c, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f).apply { setMargins(dpi(3f), 0, dpi(3f), 0) })
        addView(beepRow)
        addView(panelDone(context) { done?.invoke() })
        // -12 .. +24 dB by 1 (a tap on the value: 0 dB)
        gain.third.max = 36
        gain.third.setOnSeekBarChangeListener(object : android.widget.SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(b: android.widget.SeekBar, p: Int, user: Boolean) {
                gainDb = p - 12f
                show()
                if (user) changed?.invoke(processed, gainDb)
            }
            override fun onStartTrackingTouch(b: android.widget.SeekBar) {}
            override fun onStopTrackingTouch(b: android.widget.SeekBar) {}
        })
        gain.second.setOnClickListener {
            gain.third.progress = 12
            changed?.invoke(processed, gainDb)
        }
        gain.third.resetOnDoubleTap {   // (a double tap: 0 dB)
            gain.third.progress = 12
            changed?.invoke(processed, gainDb)
        }
    }

    // `canSwitch`: the mode may change now (not while recording)
    fun set(processed: Boolean, gainDb: Float, canUnprocessed: Boolean, canSwitch: Boolean, bits: Int,
            changed: (Boolean, Float) -> Unit, bitsChanged: (Int) -> Unit) {
        this.changed = null
        this.bits = bits
        this.bitsChanged = bitsChanged
        this.processed = processed || !canUnprocessed
        this.canUnprocessed = canUnprocessed
        this.canSwitch = canSwitch
        this.gainDb = gainDb
        gain.third.progress = (gainDb + 12).roundToInt().coerceIn(0, 36)
        show()
        this.changed = changed
    }

    // The camera's sounds on or off; `changed` from the panel
    fun setBeeps(on: Boolean, changed: (Boolean) -> Unit) {
        beeps = on
        beepsChanged = changed
        show()
    }

    // The microphone chosen and the external one plugged in (null: none); `changed` from the panel
    fun setMic(external: Boolean, name: String?, changed: ((Boolean) -> Unit)? = micChanged) {
        this.external = external
        externalName = name
        micChanged = changed
        show()
    }

    private fun pickMic(e: Boolean) {
        if (e == external) return
        if (!canSwitch) { note.text = "not while recording"; return }
        external = e
        show()
        micChanged?.invoke(e)
    }

    private fun pickBits(b: Int) {
        if (b == bits) return
        if (!canSwitch) { note.text = "not while recording"; return }
        bits = b
        show()
        bitsChanged?.invoke(b)
    }

    private fun pick(p: Boolean) {
        if (p == processed) return
        if (!canUnprocessed) return
        if (!canSwitch) { note.text = "not while recording"; return }
        processed = p
        show()
        changed?.invoke(processed, gainDb)
    }

    private fun show() {
        choices.forEachIndexed { i, c ->
            val on = (i == 1) == processed
            c.typeface = if (on) Look.SANS_BOLD else Look.SANS
            c.setTextColor(if (on) Look.ON_TEXT else if (i == 0 && !canUnprocessed) Look.FAINT else Look.TEXT)
            c.background = if (on) panelDrawable(c, 12f, Look.ON) else panelDrawable(c, 12f)
        }
        micChoices.forEachIndexed { i, c ->
            val on = (i == 1) == external
            c.typeface = if (on) Look.SANS_BOLD else Look.SANS
            c.setTextColor(if (on) Look.ON_TEXT else if (i == 1 && externalName == null) Look.DIM else Look.TEXT)
            c.background = if (on) panelDrawable(c, 12f, Look.ON) else panelDrawable(c, 12f)
        }
        micNote.setTextColor(if (external && externalName == null) Look.WARN else Look.DIM)
        micNote.text = when {
            external && externalName == null -> "no external mic plugged in: the phone's used"
            externalName == null -> "no external mic plugged in"
            external -> "in use: $externalName"
            else -> "plugged in: $externalName"
        }
        beepChoices.forEachIndexed { i, c ->
            val on = (i == 0) == beeps
            c.typeface = if (on) Look.SANS_BOLD else Look.SANS
            c.setTextColor(if (on) Look.ON_TEXT else Look.TEXT)
            c.background = if (on) panelDrawable(c, 12f, Look.ON) else panelDrawable(c, 12f)
        }
        depths.forEachIndexed { i, c ->
            val on = listOf(16, 24)[i] == bits
            c.typeface = if (on) Look.SANS_BOLD else Look.SANS
            c.setTextColor(if (on) Look.ON_TEXT else Look.TEXT)
            c.background = if (on) panelDrawable(c, 12f, Look.ON) else panelDrawable(c, 12f)
        }
        gain.second.text = String.format(java.util.Locale.US, "%+.0f dB", gainDb).replace("+0 dB", "0 dB")
        note.text = when {
            !canUnprocessed -> "this phone has no unprocessed microphone"
            processed -> "Google's: automatic gain, noise suppression"
            else -> "the microphone as it is; gain over -1 dBFS limited softly"
        }
    }
}

// The still button: a light disc in a grey ring, "Still" on it in black
class StillButton(context: Context) : View(context) {
    private val disc = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFFEEEEEE.toInt() }
    private val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0xFF888888.toInt(); style = Paint.Style.STROKE; strokeWidth = dp(4f) }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = 0xFF000000.toInt(); textSize = dp(11f); typeface = Look.SANS_BOLD; textAlign = Paint.Align.CENTER
    }

    // (as many stills on their way to the storage as it holds: the ring amber; another waits)
    var warn = false
        set(v) { if (v != field) { field = v; invalidate() } }

    init {
        isClickable = true
        contentDescription = "still"
    }

    override fun onDraw(c: Canvas) {
        val cx = width / 2f
        val cy = height / 2f
        val r = min(width, height) / 2f * (if (isPressed) 0.94f else 1f)
        disc.color = if (isPressed) 0xFFCCCCCC.toInt() else 0xFFEEEEEE.toInt()
        ring.color = if (warn) Look.WARN else 0xFF888888.toInt()
        c.drawCircle(cx, cy, r - ring.strokeWidth / 2, disc)
        c.drawCircle(cx, cy, r - ring.strokeWidth / 2, ring)
        c.drawText("Still", cx, cy + text.textSize / 3, text)
    }

    override fun drawableStateChanged() {
        super.drawableStateChanged()
        invalidate()
    }
}

// The mute button, by the sound's meter: a speaker; muted (activated), struck through
// The player's balloon: a play triangle on glass (a tap: the file browser)
class PlayBalloon(context: Context) : View(context) {
    private val paint = android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG).apply { color = Look.TEXT }
    private val path = android.graphics.Path()

    init {
        background = panelDrawable(this, 15f)
        contentDescription = "Files and player"
    }

    // (34 dp wide, or as the status bar sets it: portrait's, the middle balloons' width)
    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) = setMeasuredDimension(
        if (MeasureSpec.getMode(widthMeasureSpec) == MeasureSpec.EXACTLY) MeasureSpec.getSize(widthMeasureSpec) else dpi(34f), dpi(30f))

    override fun onDraw(canvas: android.graphics.Canvas) {
        val cx = width / 2f + dp(1.5f)   // (a triangle's look-centre: a little right of its box's)
        val cy = height / 2f
        val s = dp(6.5f)
        path.reset()
        path.moveTo(cx - s * 0.8f, cy - s)
        path.lineTo(cx + s * 0.95f, cy)
        path.lineTo(cx - s * 0.8f, cy + s)
        path.close()
        canvas.drawPath(path, paint)
    }
}

// The info balloon: "Info" on glass, as the status's balloons say theirs (a tap: the info panel at
// the screen's centre, or where it was dragged to, the rate, the free space, the focus's distance,
// the details); lit while the
// panel's open, amber when the panel has a warning (little space left). The help's after it: the
// same, saying "Help", and "Rotate" (the rotation lock's: lit while locked)
class InfoBalloon(context: Context, private val label: String = "Info") : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Look.SANS
        textSize = android.util.TypedValue.applyDimension(android.util.TypedValue.COMPLEX_UNIT_SP, 11f, context.resources.displayMetrics)
        letterSpacing = 0.03f
        textAlign = Paint.Align.CENTER
    }
    var warn = false
        set(v) { if (field != v) { field = v; invalidate() } }
    // (the status bar's text a little smaller when portrait's row is short of room)
    var scale = 1f
        set(v) { if (field != v) { field = v; paint.textSize = v * android.util.TypedValue.applyDimension(android.util.TypedValue.COMPLEX_UNIT_SP, 11f, context.resources.displayMetrics); invalidate() } }

    init {
        background = panelDrawable(this, 15f)
        contentDescription = label
    }

    override fun setActivated(activated: Boolean) {
        if (activated == isActivated) return
        super.setActivated(activated)
        background = if (activated) panelDrawable(this, 15f, 0x59FFFFFF) else panelDrawable(this, 15f)
        invalidate()
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) = setMeasuredDimension(
        if (MeasureSpec.getMode(widthMeasureSpec) == MeasureSpec.EXACTLY) MeasureSpec.getSize(widthMeasureSpec)
        else kotlin.math.ceil(paint.measureText(label)).toInt() + dpi(16f), dpi(30f))

    override fun onDraw(c: Canvas) {
        paint.color = if (warn) Look.WARN else Look.TEXT
        val fm = paint.fontMetrics
        c.drawText(label, width / 2f, height / 2f - (fm.ascent + fm.descent) / 2, paint)
    }
}

// The speaker: activated, struck through (muted); `low`, one wave (the player's volume low)
class MuteButton(context: Context) : View(context) {
    var low = false
        set(v) { if (field != v) { field = v; invalidate() } }
    private val ink = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.TEXT; style = Paint.Style.FILL }
    private val wave = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.TEXT; style = Paint.Style.STROKE; strokeWidth = dp(1.5f); strokeCap = Paint.Cap.ROUND }
    private val strike = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.REC; strokeWidth = dp(2f); strokeCap = Paint.Cap.ROUND }

    init {
        isClickable = true
        contentDescription = "sound"
    }

    override fun setActivated(activated: Boolean) {
        super.setActivated(activated)
        invalidate()
    }

    override fun onDraw(c: Canvas) {
        val s = min(width, height) / 2f
        val cx = width / 2f
        val cy = height / 2f
        val u = s * 0.55f
        ink.color = if (isActivated) Look.DIM else Look.TEXT
        wave.color = ink.color
        val body = android.graphics.Path().apply {
            moveTo(cx - u, cy - u * 0.35f); lineTo(cx - u * 0.45f, cy - u * 0.35f); lineTo(cx + u * 0.15f, cy - u * 0.85f)
            lineTo(cx + u * 0.15f, cy + u * 0.85f); lineTo(cx - u * 0.45f, cy + u * 0.35f); lineTo(cx - u, cy + u * 0.35f); close()
        }
        c.drawPath(body, ink)
        if (isActivated) {
            c.drawLine(cx - u * 1.05f, cy - u * 0.95f, cx + u * 1.05f, cy + u * 0.95f, strike)
        } else {
            val o = RectF(cx - u * 0.35f, cy - u * 0.6f, cx + u * 0.75f, cy + u * 0.6f)
            c.drawArc(o, -45f, 90f, false, wave)
            val o2 = RectF(cx - u * 0.55f, cy - u * 1.0f, cx + u * 1.05f, cy + u * 1.0f)
            if (!low) c.drawArc(o2, -45f, 90f, false, wave)
        }
    }
}

// A row of balloons (the bars' parts, each its own), centred or from the left, in as many lines as
// it needs; or, given `maxLines`, in at most those: laid out wider than it's given (its measured
// width then), the whole of it shrunk by `fit` to the width given (scaleX and scaleY, placed by
// its parent: place()), each balloon as it was, smaller
class Balloons(context: Context, private val centred: Boolean) : ViewGroup(context) {
    var gapDp = 4f   // (between balloons and lines; the status bar's tighter)
    private val gap get() = dpi(gapDp)
    // a balloon's width set from outside (0: its own)
    var fixedWidth: ((View) -> Int)? = null
    // (a balloon that starts a line of its own, whatever fits: the status bar's second row)
    var breakAt: View? = null
    var maxLines = 0   // (0: any)
    var fit = 1f
        private set

    // (the lines at width `w`: their count, the height of them all)
    private fun lines(w: Int, height: IntArray? = null): Int {
        var x = 0
        var lines = 0
        var lineH = 0
        var h = 0
        for (k in 0 until childCount) {
            val v = getChildAt(k)
            if (v.visibility == GONE) continue
            if (lines == 0 || (x > 0 && (x + v.measuredWidth > w || v === breakAt))) {
                if (lines > 0) h += lineH + gap
                lines++
                x = 0
                lineH = 0
            }
            x += v.measuredWidth + gap
            lineH = max(lineH, v.measuredHeight)
        }
        height?.set(0, h + lineH)
        return lines
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val given = MeasureSpec.getSize(widthMeasureSpec)
        val any = MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED)
        var total = 0
        for (k in 0 until childCount) {
            val v = getChildAt(k)
            if (v.visibility == GONE) continue
            val fw = fixedWidth?.invoke(v) ?: 0
            v.measure(if (fw > 0) MeasureSpec.makeMeasureSpec(fw, MeasureSpec.EXACTLY) else any, any)
            total += v.measuredWidth + gap
        }
        // (more lines than it may have: the narrowest width that has no more, found by halves)
        var w = given
        if (maxLines > 0 && given > 0 && lines(given) > maxLines) {
            var lo = given
            var hi = max(given, total)
            while (hi - lo > 1) {
                val mid = (lo + hi) / 2
                if (lines(mid) > maxLines) lo = mid else hi = mid
            }
            w = hi
        }
        fit = if (given > 0) min(1f, given.toFloat() / w) else 1f
        val height = IntArray(1)
        lines(w, height)
        setMeasuredDimension(w, height[0])
    }

    // Placed by its parent: its width given at (x, y), its top there (`fromBottom`: its bottom
    // at y), shrunk by `fit` about that edge's middle; how tall it shows
    fun place(x: Int, y: Int, given: Int, fromBottom: Boolean = false): Int {
        val l = x + (given - measuredWidth) / 2
        val t = if (fromBottom) y - measuredHeight else y
        layout(l, t, l + measuredWidth, t + measuredHeight)
        pivotX = measuredWidth / 2f
        pivotY = if (fromBottom) measuredHeight.toFloat() else 0f
        scaleX = fit
        scaleY = fit
        return kotlin.math.ceil(measuredHeight * fit).toInt()
    }

    // A balloon's place in the parent's coordinates, as it shows (shrunk or not)
    fun rectOf(v: View): RectF {
        val r = RectF(v.left.toFloat(), v.top.toFloat(), v.right.toFloat(), v.bottom.toFloat())
        matrix.mapRect(r)
        r.offset(left.toFloat(), top.toFloat())
        return r
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        val w = r - l
        val views = (0 until childCount).map { getChildAt(it) }.filter { it.visibility != GONE }
        // the lines: as measured
        val lines = mutableListOf<MutableList<View>>()
        var x = 0
        for (v in views) {
            if (lines.isEmpty() || (x > 0 && (x + v.measuredWidth > w || v === breakAt))) { lines.add(mutableListOf()); x = 0 }
            lines.last().add(v)
            x += v.measuredWidth + gap
        }
        var y = 0
        for (line in lines) {
            val lw = line.sumOf { it.measuredWidth } + gap * (line.size - 1)
            val lh = line.maxOf { it.measuredHeight }
            var lx = if (centred) (w - lw) / 2 else 0
            for (v in line) {
                v.layout(lx, y + (lh - v.measuredHeight) / 2, lx + v.measuredWidth, y + (lh - v.measuredHeight) / 2 + v.measuredHeight)
                lx += v.measuredWidth + gap
            }
            y += lh + gap
        }
    }
}

// The sound's level: a bar a channel from -60 to 0 dBFS (green, amber past -12, red past -3),
// lengthwise in the status bar (L above R); a peak meter, read each screen frame (`source`:
// channels, dB left, dB right, the peaks since its last call), up at once, down at 24 dB a second,
// the highest held 1.5 s
class LevelMeter(context: Context) : View(context) {
    var source: (() -> DoubleArray)? = null
    var lost = false
    private var channels = 2
    private val level = doubleArrayOf(-60.0, -60.0)
    private val hold = doubleArrayOf(-60.0, -60.0)
    private val holdUntil = longArrayOf(0, 0)
    private var lastNs = 0L
    private val bar = Paint()
    private val track = Paint().apply { color = 0x26FFFFFF }
    private val mark = Paint().apply { color = 0x40000000 }
    private val label = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.DIM; textSize = dp(8f); typeface = Look.SANS; textAlign = Paint.Align.CENTER }
    private val tick = object : Runnable {
        override fun run() {
            step()
            if (isShown) postOnAnimation(this)
        }
    }

    override fun onVisibilityChanged(changedView: View, visibility: Int) {
        super.onVisibilityChanged(changedView, visibility)
        removeCallbacks(tick)
        if (isShown) postOnAnimation(tick)
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        if (isShown) postOnAnimation(tick)
    }

    override fun onDetachedFromWindow() {
        removeCallbacks(tick)
        super.onDetachedFromWindow()
    }

    private fun step() {
        val v = source?.invoke() ?: return
        val now = System.nanoTime()
        val dt = if (lastNs == 0L) 0.0 else (now - lastNs) / 1e9
        lastNs = now
        if (v[0] > 0) channels = v[0].toInt()   // (no sound: the channels it had, flat)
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

    override fun onDraw(c: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        val n = if (channels >= 2) 2 else 1
        val lx = dp(9f)   // (the channels' letters)
        val x0 = lx + dp(3f)
        val x1 = w
        fun x(db: Double) = (x0 + (x1 - x0) * ((db + 60) / 60).coerceIn(0.0, 1.0)).toFloat()
        val bh = dp(4f)
        val span = bh * n + dp(3f) * (n - 1)
        for (k in 0 until n) {
            val y = (h - span) / 2 + k * (bh + dp(3f))
            c.drawRect(x0, y, x1, y + bh, track)
            val d = level[k]
            bar.color = if (d > -3) Look.REC else if (d > -12) Look.WARN else Look.GOOD
            c.drawRect(x0, y, x(d), y + bh, bar)
            for (db in listOf(-6.0, -12.0, -20.0, -40.0)) c.drawRect(x(db) - dp(0.5f), y, x(db) + dp(0.5f), y + bh, mark)
            bar.color = if (hold[k] > -3) Look.REC else Look.TEXT
            if (hold[k] > -59) c.drawRect(x(hold[k]) - dp(1f), y, x(hold[k]) + dp(1f), y + bh, bar)
            label.color = if (lost) Look.WARN else Look.DIM
            c.drawText(if (n == 1) "♪" else if (k == 0) "L" else "R", lx / 2, y + bh / 2 + label.textSize / 3, label)
        }
    }
}

// A part of the toolbar: its text, the setting it opens (null: none), its colour; `joined`: close
// to the one before (no bar between); `newLine`: a new line in portrait
class Seg(val text: String, val key: String? = null, val color: Int? = null, val joined: Boolean = false, val newLine: Boolean = false,
          val samples: List<String> = emptyList())   // (its balloon as wide as the widest of these: its width fixed)

// A drop-down's choices as a wheel, no window round it: five (or as many as there are), the chosen
// one in a balloon at the centre (near the list's ends, the list stays and the balloon moves to its
// place); the others smaller and fainter toward the wheel's ends. Turned (dragged or flung) it stops on a choice and
// takes it (`chosen`); a tap on another turns it there; a tap on the centre's closes it (`done`).
// `onCentre`: the choice at the centre, as it changes (turning too).
class Wheel(context: Context) : View(context) {
    var done: (() -> Unit)? = null
    private var items: List<String> = emptyList()
    private var warned: Set<Int> = emptySet()
    private var selection = 0
    private var chosen: ((Int) -> Unit)? = null
    var onCentre: ((Int) -> Unit)? = null
    private var minW = 0f
    private val rowH = dp(34f)
    private val rows = 5
    private var offset = 0f   // (the centre's place along the choices, px: choice k at k × rowH)
    private val scroller = android.widget.Scroller(context, android.view.animation.DecelerateInterpolator(1.6f))
    private var turning = false
    private var velocity: android.view.VelocityTracker? = null
    private var downY = 0f
    private var downOffset = 0f
    private var dragged = false
    private var ticked = -1
    private val slop = android.view.ViewConfiguration.get(context).scaledTouchSlop
    private val band = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x8C000000.toInt() }
    private val bandEdge = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x66FFFFFF; style = Paint.Style.STROKE; strokeWidth = dp(1f) }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Look.SANS; textAlign = Paint.Align.CENTER; fontFeatureSettings = "tnum"
        setShadowLayer(dp(3f), 0f, dp(0.5f), 0xE6000000.toInt())   // (legible on the picture)
    }

    fun set(items: List<String>, selection: Int, chosen: (Int) -> Unit, minWidth: Float, warned: Set<Int> = emptySet()) {
        this.items = items
        this.warned = warned
        this.selection = selection.coerceIn(0, max(0, items.size - 1))
        this.chosen = chosen
        minW = minWidth
        scroller.forceFinished(true)
        turning = false
        offset = this.selection * rowH
        ticked = this.selection
        requestLayout()
        invalidate()
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        text.textSize = dp(14f)
        text.typeface = Look.SANS_BOLD
        val widest = items.maxOfOrNull { text.measureText(it) } ?: 0f
        val w = maxOf(dp(116f), widest + dp(52f), minW).toInt()
        setMeasuredDimension(resolveSize(w, widthMeasureSpec), (rowH * shown()).toInt())
    }

    private fun maxOffset() = max(0, items.size - 1) * rowH
    private fun shown() = min(rows, max(1, items.size))
    // the list's scroll: the chosen one at the centre, but the list's ends not past the wheel's
    private fun view() = (offset - (shown() - 1) / 2 * rowH).coerceIn(0f, max(0, items.size - shown()) * rowH)
    private fun index() = (offset / rowH).roundToInt().coerceIn(0, max(0, items.size - 1))

    override fun onDraw(c: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        val cy = h / 2
        // (its choices within its own box: the layer doesn't clip its children)
        c.clipRect(0f, 0f, w, h)
        val v = view()
        val by = offset - v + rowH / 2   // (the chosen one's place)
        val bandRect = RectF(dp(4f), by - rowH / 2 + dp(1f), w - dp(4f), by + rowH / 2 - dp(1f))
        c.drawRoundRect(bandRect, bandRect.height() / 2, bandRect.height() / 2, band)
        c.drawRoundRect(bandRect, bandRect.height() / 2, bandRect.height() / 2, bandEdge)
        val first = max(0, (v / rowH).toInt() - 1)
        val last = min(items.size - 1, ((v + h) / rowH).toInt() + 1)
        for (k in first..last) {
            val y = k * rowH - v + rowH / 2
            if (y < -rowH / 2 || y > h + rowH / 2) continue
            // (d: from the wheel's centre, 0 .. 0.8 two rows off); the chosen one in full
            val d = (kotlin.math.abs(y - cy) / max(cy, rowH)).coerceIn(0f, 1f)
            val centre = kotlin.math.abs(y - by) < rowH / 2
            text.typeface = if (centre) Look.SANS_BOLD else Look.SANS
            text.textSize = dp(14f) * (if (centre) 1f else 1 - 0.2f * d)
            text.color = if (k in warned) Look.WARN else 0xFFFFFFFF.toInt()
            text.alpha = if (centre) 255 else (255 * (1 - 0.6f * d)).toInt().coerceIn(0, 255)
            c.drawText(items[k], w / 2, y + text.textSize / 3, text)
        }
    }

    // a light tick at each choice passed
    private fun tick() {
        val k = index()
        if (k != ticked) {
            ticked = k
            onCentre?.invoke(k)
            performHapticFeedback(android.view.HapticFeedbackConstants.CLOCK_TICK)
        }
    }

    private fun turnTo(k: Int) {
        scroller.forceFinished(true)
        scroller.startScroll(0, offset.roundToInt(), 0, (k * rowH - offset).roundToInt(), 240)
        turning = true
        postInvalidateOnAnimation()
    }

    // stopped: on a choice, taken
    private fun settle() {
        val k = index()
        offset = k * rowH
        invalidate()
        if (k != selection && items.isNotEmpty()) {
            selection = k
            chosen?.invoke(k)
        }
    }

    override fun computeScroll() {
        if (scroller.computeScrollOffset()) {
            offset = scroller.currY.toFloat()
            tick()
            postInvalidateOnAnimation()
        } else if (turning) {
            turning = false
            settle()
        }
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (items.isEmpty()) return true
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                scroller.forceFinished(true)
                turning = false
                velocity?.recycle()
                velocity = android.view.VelocityTracker.obtain().also { it.addMovement(e) }
                downY = e.y
                downOffset = offset
                dragged = false
                parent?.requestDisallowInterceptTouchEvent(true)
            }
            MotionEvent.ACTION_MOVE -> {
                velocity?.addMovement(e)
                val dy = e.y - downY
                if (!dragged && kotlin.math.abs(dy) > slop) dragged = true
                if (dragged) {
                    // (past the ends: a third as far)
                    var o = downOffset - dy
                    if (o < 0) o /= 3 else if (o > maxOffset()) o = maxOffset() + (o - maxOffset()) / 3
                    offset = o
                    tick()
                    invalidate()
                }
            }
            MotionEvent.ACTION_UP -> {
                velocity?.addMovement(e)
                if (dragged) {
                    val v = velocity!!.apply { computeCurrentVelocity(1000) }.yVelocity
                    scroller.fling(0, offset.roundToInt(), 0, -v.roundToInt(), 0, 0, 0, maxOffset().roundToInt())
                    // (it stops on a choice)
                    val end = ((scroller.finalY / rowH).roundToInt().coerceIn(0, max(0, items.size - 1)) * rowH).roundToInt()
                    scroller.finalY = end
                    if (scroller.duration < 200) scroller.extendDuration(200)
                    turning = true
                    postInvalidateOnAnimation()
                } else {
                    val k = ((view() + e.y) / rowH).toInt()
                    if (k == index()) done?.invoke()
                    else if (k in items.indices) turnTo(k)
                }
                velocity?.recycle()
                velocity = null
            }
            MotionEvent.ACTION_CANCEL -> {
                velocity?.recycle()
                velocity = null
                turnTo(index())
            }
        }
        return true
    }
}

// The layer: the toolbar, the dial, the meter; the drop-downs and messages
class Hud(context: Context, attrs: AttributeSet? = null) : ViewGroup(context, attrs) {
    // the settings' balloons along the top (a tap: that setting's choices), the status's along the
    // bottom; the info balloon (a tap, or one on the recording's state: the info panel at the
    // bottom's left), the mute button and the sound's meter in a balloon, the player's, at its right
    private val topRow = Balloons(context, true)
    private val bottomRow = Balloons(context, true)
    private val alerts = Balloons(context, true).apply { visibility = GONE }
    val mute = MuteButton(context)
    val play = PlayBalloon(context)
    private val infoBalloon = InfoBalloon(context)
    private val helpBalloon = InfoBalloon(context, "Help")
    private val rotateBalloon = InfoBalloon(context, "Rotate")   // (the rotation lock's: lit while locked)
    // Exit: the app closed cleanly and gone from memory (lit while it waits for the saving)
    private val exitBalloon = InfoBalloon(context, "Exit")
    var onExit: (() -> Unit)? = null
    fun showExiting(on: Boolean) { exitBalloon.isActivated = on }
    private val soundBalloon = LinearLayout(context).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        background = panelDrawable(this, 15f)
        setPadding(dpi(4f), 0, dpi(8f), 0)
    }
    private val details = TextView(context).apply {
        visibility = GONE
        textSize = 9.5f
        typeface = Look.SANS
        fontFeatureSettings = "tnum"
        setTextColor(Look.DIM)
        gravity = Gravity.START
        setLineSpacing(dp(2f), 1f)
        setPadding(dpi(10f), dpi(7f), dpi(10f), dpi(7f))
        background = panelDrawable(this, 13f, 0xB3000000.toInt())   // (as Assist's panel: ~70%, legible over the picture)
        setOnClickListener { toggleInfo() }
    }
    // (the info panel and the scope dragged: where from their own places, the layer's way; kept
    // while the app runs, within the margins whichever way it's turned)
    private var detailsDx = 0f
    private var detailsDy = 0f
    private var scopeDx = 0f
    private var scopeDy = 0f
    // (the help, its balloon after Info's; the info panel closed as it opens)
    var onHelp: (() -> Unit)? = null
    private var detailsOpen = false
    // (the info panel's warning: the info balloon amber)
    var infoWarn: Boolean
        get() = infoBalloon.warn
        set(v) { infoBalloon.warn = v }

    private fun toggleInfo() {
        detailsOpen = !detailsOpen
        setStatus(lastTop, lastBottom, lastMore)
    }
    val meter = LevelMeter(context)
    // the settings (their choices; the toolbar shows them)
    val lenses = Pill(context, "LENS")
    val format = Pill(context, "FORMAT")
    val fps = Pill(context, "FPS")
    val shutter = Pill(context, "SHUTTER")
    val iso = Pill(context, "ISO")
    val wb = Pill(context, "WB")
    val lock = Toggle(context, "AE·WB LOCK")
    val ois = Toggle(context, "OIS")
    val turnLock = Toggle(context, "ROTATION")   // (on: the controls held as they are, the files' too; its balloon the status bar's)
    val mlv = Toggle(context, "MLV")   // (on: MLV v2.1)
    val codec = Pill(context, "CODEC")
    val sound = Toggle(context, "SOUND")
    val focusModes = Pill(context, "FOCUS")
    val files = TextView(context)   // (its click: the files)
    val focus = FocusScale(context)
    val record = RecordButton(context)
    val still = StillButton(context)

    private val pills = mapOf("lens" to lenses, "format" to format, "fps" to fps, "shutter" to shutter, "iso" to iso, "wb" to wb,
        "codec" to codec, "focus" to focusModes)
    // (off and on, said as their drop-downs say them)
    private val toggles = mapOf("lock" to Triple(lock, "AE·WB auto", "AE·WB locked"), "ois" to Triple(ois, "OIS off", "OIS on"),
        "mlv" to Triple(mlv, "MLV 2.0", "MLV 2.1"), "turn" to Triple(turnLock, "Auto-rotate", "Locked"))

    private val scrim = View(context).apply { visibility = GONE; setOnClickListener { closePicker() } }
    private val picker = Wheel(context).apply { visibility = GONE; done = { closePicker() } }
    val wbPanel = WbPanel(context).apply { visibility = GONE }
    private val pull = PullPanel(context).apply { visibility = GONE; done = { closePicker() } }
    private val soundPanel = SoundPanel(context).apply { visibility = GONE; done = { closePicker() } }
    // the exposure aids and scopes: their panel (the toolbar's Assist), the scope at the top's left
    private val assistPanel = AssistPanel(context).apply { visibility = GONE; done = { closePicker() } }
    var onAssist: (() -> Unit)? = null
    val scope = ScopeView(context).apply { visibility = GONE }
    val filesPanel = FilesPanel(context).apply { visibility = GONE; onClose = { closeFiles() } }
    val cropBar = CropBar(context).apply { visibility = GONE }
    // (a tap on the sound's meter: its panel)
    var onMeter: (() -> Unit)? = null
    private val extras = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL; visibility = GONE }
    private var pickerAt: RectF? = null   // (the toolbar's part it opened from, the layer's coordinates)
    private val note = TextView(context).apply {
        visibility = GONE
        typeface = Look.SANS
        textSize = 11.5f
        setTextColor(Look.TEXT)
        gravity = Gravity.CENTER
        setPadding(dpi(14f), dpi(7f), dpi(14f), dpi(7f))
        background = panelDrawable(this, 14f, 0xD9101216.toInt())
    }
    private val hideNote = Runnable { note.animate().alpha(0f).setDuration(250).withEndAction { note.visibility = GONE }.start() }

    var landscape = false
        private set
    private var turn = 0   // the layer's rotation: 0, 90 or -90
    val currentTurn get() = turn

    // (the rotation lock's balloon: as the lock is)
    fun showTurnLock() { rotateBalloon.isActivated = turnLock.isChecked }
    val turned get() = turn
    private var insetPortrait = IntArray(4)   // left, top, right, bottom: the screen's (cutout)
    var focusShown = true
        set(v) { if (v != field) { field = v; requestLayout() } }

    // each bar's parts: their places in its text, their keys
    private var lastTop: List<Seg> = emptyList()
    private var lastBottom: List<Seg> = emptyList()
    private var lastMore: CharSequence = ""
    private var lastAlerts: List<Seg> = emptyList()

    init {
        clipChildren = false
        focusModes.items = listOf("AF-C", "AF-S", "MF")
        soundBalloon.addView(mute, LinearLayout.LayoutParams(dpi(30f), dpi(30f)))
        soundBalloon.addView(meter, LinearLayout.LayoutParams(0, dpi(22f), 1f))   // (the balloon's rest: its width set in onMeasure)
        for (v in listOf(focus, topRow, bottomRow, alerts, record, still, details)) addView(v)
        // (the status's last balloons: the info's, the sound's, the player's)
        bottomRow.addView(infoBalloon)
        bottomRow.addView(helpBalloon)
        bottomRow.addView(rotateBalloon)
        bottomRow.addView(soundBalloon)
        bottomRow.addView(play)
        bottomRow.addView(exitBalloon)
        exitBalloon.setOnClickListener { onExit?.invoke() }
        bottomRow.fixedWidth = { v -> bottomWidths[v] ?: 0 }
        bottomRow.gapDp = 3f
        infoBalloon.setOnClickListener { toggleInfo() }
        // the info panel and the scope float: dragged anywhere; a tap, their own (the panel closes,
        // the scope steps to the next)
        floating(details) { dx, dy -> detailsDx += dx; detailsDy += dy }
        floating(scope) { dx, dy -> scopeDx += dx; scopeDy += dy }
        rotateBalloon.setOnClickListener { v ->
            open("turn", bottomRow.rectOf(v))
        }
        helpBalloon.setOnClickListener {
            if (detailsOpen) toggleInfo()
            onHelp?.invoke()
        }
        play.setOnClickListener { files.performClick() }
        mute.isActivated = !sound.isChecked
        meter.setOnClickListener { onMeter?.invoke() }
        soundBalloon.setOnClickListener { onMeter?.invoke() }
        mute.setOnClickListener {
            if (!sound.isEnabled) message("sound: not now") else sound.isChecked = !sound.isChecked
            mute.isActivated = !sound.isChecked
        }
        addView(scope)
        addView(scrim)
        addView(picker)
        addView(extras)
        addView(pull)
        addView(soundPanel)
        addView(assistPanel)
        addView(cropBar)
        addView(wbPanel)
        addView(filesPanel)
        addView(note)
    }

    // The settings' balloons (top), the status's (bottom) and the details above the latter (shown
    // when the recording's state is tapped)
    // (warnings, `alerts`: a line of their own under the settings, the rows' balloons kept as they are)
    fun setStatus(topSegs: List<Seg>, bottomSegs: List<Seg>, more: CharSequence, alertSegs: List<Seg> = lastAlerts) {
        lastTop = topSegs
        lastBottom = bottomSegs
        lastMore = more
        lastAlerts = alertSegs
        fill(topRow, topSegs)
        fill(bottomRow, bottomSegs)
        fill(alerts, alertSegs)
        val a = if (alertSegs.isEmpty()) GONE else VISIBLE
        if (alerts.visibility != a) {
            alerts.visibility = a
            requestLayout()
        }
        mute.isActivated = !sound.isChecked
        details.text = more
        val show = detailsOpen && more.isNotEmpty()
        infoBalloon.isActivated = show
        if ((details.visibility == VISIBLE) != show) {
            details.visibility = if (show) VISIBLE else GONE
            requestLayout()
        }
    }

    private fun fill(row: Balloons, segs: List<Seg>) {
        // (the bottom row's last: the info's, the help's, the rotation's, the sound's balloon, the player's and Exit, kept)
        val tail = if (row === bottomRow) 6 else 0
        while (row.childCount - tail > segs.size) row.removeViewAt(segs.size)
        while (row.childCount - tail < segs.size) {
            row.addView(TextView(context).apply {
                textSize = 11f
                typeface = Look.SANS
                fontFeatureSettings = "tnum"
                letterSpacing = 0.03f
                gravity = Gravity.CENTER
                isSingleLine = true
                includeFontPadding = false
                // (the status bar's a little tighter: it fits portrait's width)
                val pad = dpi(if (row === bottomRow) 4f else 9f)
                setPadding(pad, 0, pad, 0)
                minHeight = dpi(30f)
                minimumHeight = dpi(30f)
                setOnClickListener { v -> open(v.tag as String?, row.rectOf(v)) }
            }, row.childCount - tail)
        }
        var changed = false
        segs.forEachIndexed { k, g ->
            val t = row.getChildAt(k) as TextView
            if (t.text.toString() != g.text) { t.text = g.text; changed = true }
            t.setTextColor(g.color ?: Look.TEXT)
            t.tag = g.key
            // (the width fixed: the widest it may say, the text itself if it says more)
            val textW = (g.samples + g.text).maxOf { t.paint.measureText(it) }
            val px = kotlin.math.ceil(textW).toInt() + t.paddingLeft + t.paddingRight
            if (t.minWidth != px) { t.width = px; changed = true }
            val tint = if (g.color == Look.REC) 0x59FF3B30 else Look.PANEL
            if (t.getTag(R.id.hud) != tint) {
                t.background = panelDrawable(t, 15f, tint)
                t.setTag(R.id.hud, tint)
            }
        }
        if (changed) row.requestLayout()
    }

    private fun open(key: String?, anchor: RectF) {
        val p = pills[key]
        val t = toggles[key]
        when {
            key == null || key == "rec" -> toggleInfo()
            key == "files" -> files.performClick()
            key == "assist" -> onAssist?.invoke()
            p != null -> {
                if (!p.isEnabled) { message("${p.label.lowercase()}: not now"); return }
                if (p.items.isEmpty()) return
                openPicker(p.label, p.items, p.selection, anchor, p.actions, { p.onAction?.invoke(it) }, p.warned) { p.choose(it) }
                picker.done = { closePicker(); p.onChosenTap?.invoke(p.selection) }
            }
            t != null -> {
                val (box, off, on) = t
                if (!box.isEnabled) { message("${box.label.lowercase()}: not now"); return }
                openPicker(box.label, listOf(off, on), if (box.isChecked) 1 else 0, anchor) { box.isChecked = it == 1 }
            }
        }
    }

    // The sound's meter shown or not (channels 0: off; its levels it reads itself)
    // (the meter always there, the layer not laid out again: no sound, muted or the camera
    // reopening, it stays flat)
    fun setSound(channels: Int, lost: Boolean) {
        meter.lost = lost && channels > 0
    }

    // The phone's rotation (OrientationEventListener's degrees): portrait, or landscape either way
    // (upside down: as it was), with some hysteresis
    fun turnFor(degrees: Int) {
        val want = when {
            degrees in 60..120 -> -90
            degrees in 240..300 -> 90
            degrees >= 330 || degrees <= 30 -> 0
            else -> return
        }
        turnTo(want)
    }

    private var turning = false   // (a turn's fade under way)

    // `turn` is where it's going, `rotation` where it is: a turn not done (its fade cancelled, or
    // never run, the window hidden meanwhile) is done again, never taken as done
    fun turnTo(t: Int) {
        if (t == turn && (turning || rotation == t.toFloat())) return
        turn = t
        closePicker()
        fun apply() {
            rotation = t.toFloat()
            landscape = t != 0
            requestLayout()
        }
        animate().cancel()
        // (not shown: at once; an animation there may never end)
        if (!isAttachedToWindow || !isLaidOut || windowVisibility != VISIBLE) {
            turning = false
            alpha = 1f
            apply()
            return
        }
        turning = true
        animate().alpha(0f).setDuration(90).withEndAction {
            turning = false
            if (turn != t) return@withEndAction
            apply()
            animate().alpha(1f).setDuration(140).start()
        }.start()
        // (whatever became of the fade: turned and shown after half a second)
        postDelayed({
            if (turn != t) return@postDelayed
            if (rotation != t.toFloat()) { animate().cancel(); apply() }
            turning = false
            alpha = 1f   // (the fade-in over by then: 230 ms at most)
        }, 500)
    }

    fun setInsets(left: Int, top: Int, right: Int, bottom: Int) {
        insetPortrait = intArrayOf(left, top, right, bottom)
        requestLayout()
    }

    // the camera's hole: how far in it reaches from each edge (the screen's: left, top, right, bottom)
    private var holePortrait = IntArray(4)
    fun setHole(depths: IntArray) {
        if (depths.contentEquals(holePortrait)) return
        holePortrait = depths.copyOf()
        requestLayout()
    }

    // the camera's hole itself (the screen's): no control on it
    private var holeBoxes: List<android.graphics.Rect> = emptyList()
    fun setHoleBox(boxes: List<android.graphics.Rect>) {
        if (boxes == holeBoxes) return
        holeBoxes = boxes
        requestLayout()
    }

    // a rectangle of the screen's in the layer's own coordinates (as turned)
    private var screenW = 0
    private var screenH = 0
    private fun turned(r: android.graphics.Rect): RectF {
        val sw = screenW.toFloat()
        val sh = screenH.toFloat()
        return when (turn) {
            90 -> RectF(r.top.toFloat(), sw - r.right, r.bottom.toFloat(), sw - r.left)    // (x: the screen's y; y: from its right)
            -90 -> RectF(sh - r.bottom, r.left.toFloat(), sh - r.top, r.right.toFloat())   // (x: up from its bottom; y: its x)
            else -> RectF(r)
        }
    }

    // the cutout's insets (or the hole's), in the layer's own coordinates (as turned)
    private fun cutout(of: IntArray = insetPortrait): IntArray {
        val (l, t, r, b) = of.toList()
        return when (turn) {
            90 -> intArrayOf(t, r, b, l)    // turned clockwise: its top is the screen's right...
            -90 -> intArrayOf(b, l, t, r)
            else -> intArrayOf(l, t, r, b)
        }
    }

    // what the controls keep clear of: the cutout's edge in portrait (the status under it); in
    // landscape the side the camera's hole is on,
    // all of that side's controls in by as far as they reach
    private fun insets(): IntArray {
        if (!landscape) return cutout()
        val w = if (landscape) screenH else screenW
        var l = 0
        var r = 0
        for (b in holeBoxes) {
            val a = turned(b)
            if (a.centerX() < w / 2) l = max(l, kotlin.math.ceil(a.right).toInt()) else r = max(r, (w - a.left).toInt())
        }
        // (the margin there smaller: the hole's outline is close)
        val less = dpi(6f)
        return intArrayOf(max(0, l - less), 0, max(0, r - less), 0)
    }

    // A note a moment (`untilTouch`: until the next touch anywhere)
    fun message(text: String, untilTouch: Boolean = false) {
        removeCallbacks(hideNote)
        note.text = text
        note.alpha = 1f
        note.visibility = VISIBLE
        noteHeld = untilTouch
        requestLayout()
        if (!untilTouch) postDelayed(hideNote, 2400)
    }

    private var noteHeld = false

    // (every touch passes here first, the picture's too: a held note goes at the next one)
    override fun dispatchTouchEvent(ev: MotionEvent): Boolean {
        if (noteHeld && ev.actionMasked == MotionEvent.ACTION_DOWN) {
            noteHeld = false
            hideNote.run()
        }
        return super.dispatchTouchEvent(ev)
    }

    // the choices under the balloon `anchor`, as a wheel; a new choice: `chosen`
    private fun openPicker(title: String, items: List<String>, selection: Int, anchor: RectF,
                           actions: (Int) -> List<String> = { emptyList() }, act: ((Int) -> Unit)? = null,
                           warned: Set<Int> = emptySet(), chosen: (Int) -> Unit) {
        pickerAt = anchor
        picker.done = { closePicker() }
        picker.contentDescription = title
        picker.set(items, selection, chosen, anchor.width(), warned)
        // (the centre's choice's actions under the wheel, as it turns)
        picker.onCentre = { k -> showExtras(actions(k), act) }
        showExtras(actions(selection), act)
        scrim.visibility = VISIBLE
        picker.visibility = VISIBLE
        requestLayout()
    }

    fun closePicker() {
        pickerAt = null
        scrim.visibility = GONE
        picker.visibility = GONE
        picker.onCentre = null
        extras.visibility = GONE
        pull.visibility = GONE
        soundPanel.visibility = GONE
        assistPanel.visibility = GONE
    }

    fun openAssist(now: AssistPanel.Choices, changed: (AssistPanel.Choices) -> Unit) {
        closePicker()
        assistPanel.set(now)
        assistPanel.changed = changed
        scrim.visibility = VISIBLE
        assistPanel.visibility = VISIBLE
        requestLayout()
    }

    // The scope shown (Assist.SCOPES' index; 0: none) and the grey line's stops
    fun showScope(kind: Int, grey: Float) {
        scope.grey = grey
        scope.kind = kind
        val v = if (kind == 0) GONE else VISIBLE
        if (scope.visibility != v) {
            scope.visibility = v
            requestLayout()
        }
    }

    // The file browser (kept open as the phone turns; a tap outside, ✕ or Back closes it, Back a
    // selection first)
    val filesOpen get() = filesPanel.visibility == VISIBLE
    var onFilesClosed: (() -> Unit)? = null

    fun openFiles() {
        closePicker()
        filesPanel.visibility = VISIBLE
        filesPanel.refresh()
        requestLayout()
    }

    fun closeFiles() {
        if (!filesOpen) return
        filesPanel.cancelSelection()
        filesPanel.visibility = GONE
        onFilesClosed?.invoke()
    }

    // Back in the browser: a selection ended first, else the browser closed
    fun backFiles() {
        if (!filesPanel.cancelSelection()) closeFiles()
    }

    // The sound panel's microphone (kept up to date as one is plugged in or out, open or not)
    fun soundMic(external: Boolean, name: String?, changed: (Boolean) -> Unit) = soundPanel.setMic(external, name, changed)
    fun soundBeeps(on: Boolean, changed: (Boolean) -> Unit) = soundPanel.setBeeps(on, changed)

    fun openSound(processed: Boolean, gainDb: Float, canUnprocessed: Boolean, canSwitch: Boolean, bits: Int,
                  changed: (Boolean, Float) -> Unit, bitsChanged: (Int) -> Unit) {
        closePicker()
        soundPanel.set(processed, gainDb, canUnprocessed, canSwitch, bits, changed, bitsChanged)
        scrim.visibility = VISIBLE
        soundPanel.visibility = VISIBLE
        requestLayout()
    }

    // the actions under the wheel: in full, as its centre's choice is drawn, a tap does one (and
    // closes the drop-down)
    private var extrasShown: List<String> = emptyList()
    private fun showExtras(actions: List<String>, act: ((Int) -> Unit)?) {
        if (actions != extrasShown) {
            extrasShown = actions
            extras.removeAllViews()
            for ((i, a) in actions.withIndex()) extras.addView(TextView(context).apply {
                text = a
                textSize = 14f
                typeface = Look.SANS_BOLD
                setTextColor(0xFFFFFFFF.toInt())
                setShadowLayer(dp(3f), 0f, dp(0.5f), 0xE6000000.toInt())
                gravity = Gravity.CENTER
                setOnClickListener {
                    closePicker()   // (first: the action may open something of its own)
                    act?.invoke(i)
                }
            }, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dpi(34f)))
        }
        val v = if (actions.isEmpty()) GONE else VISIBLE
        if (extras.visibility != v) {
            extras.visibility = v
            requestLayout()
        }
    }

    // A free crop's editing: its bar (`ratio`: the shape kept, 0 free); and its end
    fun openCrop(ratio: Float) {
        closePicker()
        cropBar.set(ratio)
        cropBar.visibility = VISIBLE
        requestLayout()
    }

    // Manual white balance's panel in the record buttons' place
    fun openWb() {
        closePicker()
        wbPanel.visibility = VISIBLE
        requestLayout()
    }

    fun closeWb() {
        if (wbPanel.visibility == GONE) return
        wbPanel.visibility = GONE
        requestLayout()
    }

    fun closeCrop() {
        if (cropBar.visibility == GONE) return
        cropBar.visibility = GONE
        requestLayout()
    }

    // The focus pull's settings, a small panel at the centre: its time, its ease in and out
    fun openPull(seconds: Float, easeIn: Int, easeOut: Int, changed: (Float, Int, Int) -> Unit) {
        closePicker()
        pull.set(seconds, easeIn, easeOut, changed)
        scrim.visibility = VISIBLE
        pull.visibility = VISIBLE
        requestLayout()
    }

    // A view that floats: dragged anywhere (in its own coordinates: the layer's, turned or not; the
    // point under the finger stays under it), `moved` given each step's offset, the layer laid out
    // again; a tap (no move past the slop) its click
    private fun floating(v: View, moved: (Float, Float) -> Unit) {
        val slop = android.view.ViewConfiguration.get(context).scaledTouchSlop
        var downX = 0f
        var downY = 0f
        var dragging = false
        v.setOnTouchListener { view, e ->
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    downX = e.x
                    downY = e.y
                    dragging = false
                    view.isPressed = true
                }
                MotionEvent.ACTION_MOVE -> {
                    if (!dragging && kotlin.math.hypot(e.x - downX, e.y - downY) > slop) {
                        dragging = true
                        view.isPressed = false
                        view.parent?.requestDisallowInterceptTouchEvent(true)
                    }
                    if (dragging) {
                        moved(e.x - downX, e.y - downY)
                        requestLayout()
                    }
                }
                MotionEvent.ACTION_UP -> {
                    view.isPressed = false
                    if (!dragging) view.performClick()
                }
                MotionEvent.ACTION_CANCEL -> view.isPressed = false
            }
            true
        }
    }

    // --- measuring and placing ---

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        // the screen's size; turned, the layer's sides swap (the parent centres it, the rotation
        // lays it over the screen)
        val sw = MeasureSpec.getSize(widthMeasureSpec)
        val sh = MeasureSpec.getSize(heightMeasureSpec)
        screenW = sw
        screenH = sh
        val w = if (landscape) sh else sw
        val h = if (landscape) sw else sh
        setMeasuredDimension(w, h)
        val side = side()
        val inner = w - 2 * side
        fitBottom(inner)
        val any = MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED)
        fun at(v: View, width: Int, height: Int) = v.measure(MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY), MeasureSpec.makeMeasureSpec(height, MeasureSpec.EXACTLY))
        // the rows: the width between the margins, their balloons centred
        topRow.measure(MeasureSpec.makeMeasureSpec(inner, MeasureSpec.EXACTLY), any)
        bottomRow.measure(MeasureSpec.makeMeasureSpec(inner, MeasureSpec.EXACTLY), any)
        alerts.measure(MeasureSpec.makeMeasureSpec(inner, MeasureSpec.EXACTLY), any)
        details.measure(MeasureSpec.makeMeasureSpec(inner, MeasureSpec.AT_MOST), any)
        note.measure(MeasureSpec.makeMeasureSpec(inner, MeasureSpec.AT_MOST), any)   // (a long one: in lines)
        at(record, dpi(96f), dpi(96f))
        at(still, dpi(44f), dpi(44f))
        at(scrim, w, h)
        picker.measure(MeasureSpec.makeMeasureSpec(dpi(240f), MeasureSpec.AT_MOST), MeasureSpec.makeMeasureSpec((h * 0.62f).toInt(), MeasureSpec.AT_MOST))
        pull.measure(MeasureSpec.makeMeasureSpec(min(dpi(300f), inner), MeasureSpec.EXACTLY), any)
        soundPanel.measure(MeasureSpec.makeMeasureSpec(min(dpi(300f), inner), MeasureSpec.EXACTLY), any)
        // (landscape: two columns, twice as wide)
        assistPanel.landscape = landscape
        assistPanel.measure(MeasureSpec.makeMeasureSpec(min(dpi(if (landscape) 640f else 320f), inner), MeasureSpec.EXACTLY), any)
        scope.measure(any, any)
        // (the file browser: over all of it, its card within the margins)
        val ins = insets()
        filesPanel.setPadding(side, ins[1] + dpi(10f), side, ins[3] + dpi(10f))
        at(filesPanel, w, h)
        cropBar.measure(MeasureSpec.makeMeasureSpec(min(dpi(360f), inner), MeasureSpec.EXACTLY), any)
        wbPanel.measure(MeasureSpec.makeMeasureSpec(min(dpi(340f), inner), MeasureSpec.EXACTLY), any)
        extras.measure(MeasureSpec.makeMeasureSpec(picker.measuredWidth, MeasureSpec.EXACTLY), any)
    }

    // the margin at either side, the same both sides (the larger: the camera's hole's)
    // The status bar's widths: the recording's state and the sound's balloon one width (the long
    // ones), the middle ones (MLV, Assist, Info, Help, Rotate) another (the widest of their texts).
    // Landscape: one row, the player's its own, the long ones 140 dp at most (their text smaller,
    // down to 70%, if even their own won't fit; then the sound's the rest after the state's).
    // Portrait: two rows of four (the state, MLV, Assist, Info; Help, Rotate, the sound, the
    // player), the player as wide as the middle ones, the long ones each row's rest: as wide as the
    // screen, their edges in line
    private val bottomWidths = HashMap<View, Int>()
    private val textScaled = java.util.WeakHashMap<View, Float>()
    private val basePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        typeface = Look.SANS
        textSize = android.util.TypedValue.applyDimension(android.util.TypedValue.COMPLEX_UNIT_SP, 11f, context.resources.displayMetrics)
        letterSpacing = 0.03f
        fontFeatureSettings = "tnum"
    }

    private fun fitBottom(inner: Int) {
        bottomWidths.clear()
        // (the rows' gap set before it's used: turned, the widths are made with the new one)
        val rows = !landscape
        bottomRow.gapDp = if (rows) 4f else 3f
        bottomRow.breakAt = if (rows) helpBalloon else null
        // (the bars' lines: one in landscape, two in portrait; more needed, the bar shrunk instead)
        bottomRow.maxLines = if (rows) 2 else 1
        topRow.maxLines = if (rows) 2 else 1
        val gap = dpi(bottomRow.gapDp)
        val soundOwn = dpi(30f) + dpi(12f)   // (the mute button, the balloon's padding)
        val meterMin = dpi(if (landscape) 74f else 16f)
        val segs = lastBottom
        val n = bottomRow.childCount - 6
        var scale = 1f
        var long = soundOwn + meterMin
        var soundLong = long
        if (segs.size == 3 && n == 3) {
            fun widest(texts: List<String>) = texts.maxOf { basePaint.measureText(it) }
            val stateText = widest(segs[0].samples + segs[0].text)
            // (the middle ones, MLV, Assist, Info, Help, Rotate and Exit: one width, the widest's)
            val shortText = max(max(widest(segs[1].samples + segs[1].text), widest(segs[2].samples + segs[2].text)), widest(listOf("Info", "Help", "Rotate", "Exit")))
            val soundNeed = soundOwn + meterMin
            var short: Int
            // (the text smaller until the two long ones fit: as wide as each other where there's room,
            // else the state's as it needs and the sound's the rest)
            while (true) {
                val pad = 2 * dp(4f) * scale
                short = kotlin.math.ceil(shortText * scale + pad).toInt()
                val stateNeed = kotlin.math.ceil(stateText * scale + pad).toInt()
                if (rows) {
                    // (the first row: the state and three the middle's width; the second: Help,
                    // Rotate, the sound, play and Exit, the sound the rest)
                    // (no room at the text's smallest: the rows as wide as they need, both the same,
                    // the bar shrunk as a whole)
                    val rowW = max(inner, max(stateNeed + 3 * short + 3 * gap, soundNeed + 4 * short + 4 * gap))
                    if (rowW == inner || scale <= 0.701f) {
                        long = rowW - 3 * short - 3 * gap
                        soundLong = rowW - 4 * short - 4 * gap
                        break
                    }
                    scale -= 0.025f
                    continue
                }
                val free = inner - 6 * short - play.measuredWidthOr(dpi(34f)) - 8 * gap   // (the two long ones')
                if (free >= stateNeed + soundNeed || scale <= 0.701f) {
                    val half = free / 2
                    if (half >= max(stateNeed, soundNeed)) {
                        long = if (landscape) min(half, max(max(stateNeed, soundNeed), dpi(140f))) else half
                        soundLong = long
                    } else {
                        long = stateNeed
                        soundLong = max(soundNeed, free - stateNeed)
                    }
                    break
                }
                scale -= 0.025f
            }
            for (k in 0 until 3) {
                val t = bottomRow.getChildAt(k) as TextView
                // (set once a scale: the size read back isn't the one set at a large font)
                if (textScaled[t] != scale) { t.textSize = 11f * scale; textScaled[t] = scale }
                val pad = (dp(4f) * scale).toInt()
                if (t.paddingLeft != pad) t.setPadding(pad, 0, pad, 0)
                bottomWidths[t] = if (k == 0) long else short
            }
            for (v in listOf(infoBalloon, helpBalloon, rotateBalloon, exitBalloon)) bottomWidths[v] = short
            if (rows) bottomWidths[play] = short
        }
        for (v in listOf(infoBalloon, helpBalloon, rotateBalloon, exitBalloon)) v.scale = scale
        bottomWidths[soundBalloon] = soundLong
    }

    private fun View.measuredWidthOr(fallback: Int): Int {
        if (measuredWidth == 0) measure(MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED), MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED))
        return if (measuredWidth > 0) measuredWidth else fallback
    }

    private fun side(): Int {
        val ins = insets()
        return max(ins[0], ins[2]) + dpi(10f)
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        val w = r - l
        val h = b - t
        val ins = insets()
        val gap = dpi(6f)
        val side = side()
        val left = side
        val right = w - side
        val top = ins[1] + dpi(10f)
        val bottom = h - ins[3] - dpi(10f)
        fun place(v: View, x: Int, y: Int) = v.layout(x, y, x + v.measuredWidth, y + v.measuredHeight)
        fun fit(v: View, l0: Int, t0: Int, r0: Int, b0: Int) {
            v.measure(MeasureSpec.makeMeasureSpec(r0 - l0, MeasureSpec.EXACTLY), MeasureSpec.makeMeasureSpec(b0 - t0, MeasureSpec.EXACTLY))
            v.layout(l0, t0, r0, b0)
        }

        // the settings along the top, the status along the bottom, both centred
        // (each in its lines, shrunk as a whole where they'd need more: see Balloons)
        val statusBottom = top + topRow.place(left, top, right - left)
        val infoTop = bottom - bottomRow.place(left, bottom, right - left, fromBottom = true)
        // (in landscape: Exit out to the end, its edge in line with the settings' last balloon's)
        exitBalloon.translationX = 0f
        if (landscape && exitBalloon.visibility == VISIBLE) {
            val last = (topRow.childCount - 1 downTo 0).map { topRow.getChildAt(it) }.firstOrNull { it.visibility != GONE }
            if (last != null) {
                val dx = (topRow.rectOf(last).right - bottomRow.rectOf(exitBalloon).right) / bottomRow.fit
                if (dx > 0) exitBalloon.translationX = dx   // (only further out: never onto its neighbour)
            }
        }
        val alertsBottom = if (alerts.visibility == VISIBLE) {
            place(alerts, left, statusBottom + gap)
            statusBottom + gap + alerts.measuredHeight
        } else statusBottom
        // (the info panel: centred on the screen)
        if (details.visibility == VISIBLE) {
            // (where it was dragged to, within the margins; the offset kept as it lies)
            val x = ((w - details.measuredWidth) / 2 + detailsDx).coerceIn(left.toFloat(), max(left, right - details.measuredWidth).toFloat())
            val y = ((h - details.measuredHeight) / 2 + detailsDy).coerceIn(top.toFloat(), max(top, bottom - details.measuredHeight).toFloat())
            detailsDx = x - (w - details.measuredWidth) / 2
            detailsDy = y - (h - details.measuredHeight) / 2
            place(details, x.toInt(), y.toInt())
        }

        // the arch: between the bars, open to the edge (right; portrait: bottom); the record and
        // still buttons in a line across its opening, the pair centred on its centre (by what shows
        // of them: the record button's ring, the still button's disc)
        val recR = record.measuredWidth / 2f * 0.8f
        val stillR = still.measuredWidth / 2f
        val apart = dp(66f)
        val recAt = (stillR + apart - recR) / 2   // (from the centre, toward the record button's side)
        val stillAt = recAt - apart
        val inward = dp(12f)   // (from the opening's line in toward the arch)
        val outer: Float
        val ox: Float
        val oy: Float
        if (landscape) {
            outer = min(dp(150f), (infoTop - statusBottom - 2 * gap) / 2f)
            val band = outer * 0.36f
            ox = right - band / 2
            oy = (statusBottom + infoTop) / 2f
            fit(focus, (ox - outer - dp(4f)).toInt(), (oy - outer - dp(4f)).toInt(), (ox + band / 2 + dp(4f)).toInt(), (oy + outer + dp(4f)).toInt())
            focus.shape(ox - focus.left, oy - focus.top, outer, outer - band, 90.0, 270.0, 94.0, 266.0)
            place(still, (ox - inward - still.measuredWidth / 2).toInt(), (oy + stillAt - still.measuredHeight / 2).toInt())
            place(record, (ox - inward - record.measuredWidth / 2).toInt(), (oy + recAt - record.measuredHeight / 2).toInt())
        } else {
            outer = min(dp(165f), (right - left) / 2f - dp(10f))
            val band = outer * 0.36f
            ox = w / 2f
            oy = infoTop - gap - band / 2
            fit(focus, (ox - outer - dp(4f)).toInt(), (oy - outer - dp(4f)).toInt(), (ox + outer + dp(4f)).toInt(), (oy + band / 2 + dp(4f)).toInt())
            focus.shape(ox - focus.left, oy - focus.top, outer, outer - band, 180.0, 360.0, 184.0, 356.0)
            place(still, (ox - stillAt - still.measuredWidth / 2).toInt(), (oy - inward - still.measuredHeight / 2).toInt())
            place(record, (ox - recAt - record.measuredWidth / 2).toInt(), (oy - inward - record.measuredHeight / 2).toInt())
        }
        // (the dial: in MF alone; while a crop is edited, its bar in the buttons' place)
        val editing = cropBar.visibility == VISIBLE || wbPanel.visibility == VISIBLE
        focus.visibility = if (focusShown && focus.isEnabled && !editing) VISIBLE else INVISIBLE
        record.visibility = if (editing) INVISIBLE else VISIBLE
        still.visibility = if (editing) INVISIBLE else VISIBLE
        place(cropBar, (w - cropBar.measuredWidth) / 2, infoTop - gap - cropBar.measuredHeight)
        // (landscape: at the side, the picture's middle seen)
        if (landscape) place(wbPanel, left, max(statusBottom + gap, (statusBottom + infoTop - wbPanel.measuredHeight) / 2))
        else place(wbPanel, (w - wbPanel.measuredWidth) / 2, infoTop - gap - wbPanel.measuredHeight)

        scrim.layout(0, 0, w, h)
        pickerAt?.let { a ->
            // under its part of the toolbar, within the layer; a status balloon's: over it, beside
            // the record and still buttons (to their left, else their right), not over them; no room
            // either side: over them
            var px = (a.centerX().toInt() - picker.measuredWidth / 2).coerceIn(left, max(left, right - picker.measuredWidth))
            if (a.centerY() < h / 2f) {
                place(picker, px, statusBottom + gap)
                place(extras, px, statusBottom + gap + picker.measuredHeight)
            } else {
                var py = infoTop - gap - picker.measuredHeight - extras.measuredHeight
                val bl = min(record.left, still.left) - gap
                val br = max(record.right, still.right) + gap
                val bt = min(record.top, still.top)
                if (px < br && px + picker.measuredWidth > bl && py < max(record.bottom, still.bottom) && infoTop - gap > bt) {
                    when {
                        bl - picker.measuredWidth >= left -> px = bl - picker.measuredWidth
                        br + picker.measuredWidth <= right -> px = br
                        else -> py = bt - gap - picker.measuredHeight - extras.measuredHeight
                    }
                }
                place(picker, px, py)
                place(extras, px, py + picker.measuredHeight)
            }
        }
        // (the notes: in the screen's middle, either way the phone is held)
        place(note, (w - note.measuredWidth) / 2, (h - note.measuredHeight) / 2)
        place(pull, (w - pull.measuredWidth) / 2, (h - pull.measuredHeight) / 2)
        place(soundPanel, (w - soundPanel.measuredWidth) / 2, (h - soundPanel.measuredHeight) / 2)
        place(assistPanel, (w - assistPanel.measuredWidth) / 2, (h - assistPanel.measuredHeight) / 2)
        if (scope.visibility == VISIBLE) {
            // (under the alerts at the left, or where it was dragged to, within the margins)
            val x = (left + scopeDx).coerceIn(left.toFloat(), max(left, right - scope.measuredWidth).toFloat())
            val y = (alertsBottom + gap + scopeDy).coerceIn(top.toFloat(), max(top, bottom - scope.measuredHeight).toFloat())
            scopeDx = x - left
            scopeDy = y - (alertsBottom + gap)
            place(scope, x.toInt(), y.toInt())
        }
        place(filesPanel, 0, 0)
    }

    // (touches the controls don't take go on to the preview below)
    override fun onInterceptTouchEvent(ev: MotionEvent) = false
}
