// The camera screen's controls: one layer over the preview, upright as the phone is held. The
// activity stays portrait (the preview and the camera session never restart, a recording goes on
// through a turn): this layer alone turns, laid out for portrait or landscape.
//
// A cinema camera's screen: the picture first, the controls small at its edges on thin glass. A
// one-line status across the top; the exposure's pills stacked bottom-left, the lenses top-left;
// on the right a dial, the lens's distance on its rim and the record button at its centre, the
// other pills stacked above and below it. Pills open their choices inside the layer (a Spinner's
// popup wouldn't turn).
//
// SPDX-License-Identifier: GPL-2.0-or-later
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
import android.graphics.drawable.StateListDrawable
import android.text.SpannableStringBuilder
import android.text.Spanned
import android.text.style.ForegroundColorSpan
import android.util.AttributeSet
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.widget.CheckBox
import android.widget.ImageButton
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt
import kotlin.math.sin

object Look {
    const val PANEL = 0x59000000             // thin glass: black, ~35%
    const val DIAL = 0x47000000              // the dial's disk
    const val EDGE = 0x38FFFFFF              // a hairline edge
    const val TEXT = 0xF2FFFFFF.toInt()
    const val DIM = 0x99FFFFFF.toInt()
    const val FAINT = 0x66FFFFFF
    const val ON = 0xE6FFFFFF.toInt()        // a chosen chip
    const val ON_TEXT = 0xFF101214.toInt()
    const val REC = 0xFFFF3B30.toInt()
    const val WARN = 0xFFFFB300.toInt()
    const val GOOD = 0xFF4CDB4C.toInt()
    val MONO: Typeface = Typeface.MONOSPACE
    val SANS: Typeface = Typeface.create("sans-serif-condensed", Typeface.NORMAL)
    val SANS_BOLD: Typeface = Typeface.create("sans-serif-condensed", Typeface.BOLD)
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
class Pill(context: Context, private val label: String) : TextView(context) {
    var items: List<String> = emptyList()
        set(v) { field = v; refresh() }
    var selection = -1
        private set
    var onSelect: ((Int) -> Unit)? = null
    var opener: ((Pill) -> Unit)? = null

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
class Toggle(context: Context, private val label: String) : CheckBox(context) {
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

// Several, one chosen (the lenses): small chips
class Chips(context: Context) : LinearLayout(context) {
    var items: List<String> = emptyList()
        set(v) { field = v; build() }
    var selection = -1
        private set
    var onSelect: ((Int) -> Unit)? = null

    fun setSelection(i: Int) {
        selection = i
        for (k in 0 until childCount) getChildAt(k).isActivated = k == i
    }

    private fun build() {
        removeAllViews()
        items.forEachIndexed { k, label ->
            val t = TextView(context)
            t.text = label
            t.pillText()
            t.minWidth = dpi(40f)
            t.background = StateListDrawable().apply {
                addState(intArrayOf(android.R.attr.state_activated), panelDrawable(t, 14f, Look.ON, Look.ON))
                addState(intArrayOf(), panelDrawable(t, 14f))
            }
            t.setTextColor(ColorStateList(arrayOf(intArrayOf(android.R.attr.state_activated), intArrayOf()), intArrayOf(Look.ON_TEXT, Look.TEXT)))
            t.isActivated = k == selection
            t.setOnClickListener {
                if (!isEnabled || k == selection) return@setOnClickListener
                setSelection(k)
                onSelect?.invoke(k)
            }
            val lp = LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT)
            lp.setMargins(0, 0, dpi(5f), dpi(5f))
            addView(t, lp)
        }
    }

    override fun setEnabled(enabled: Boolean) {
        super.setEnabled(enabled)
        alpha = if (enabled) 1f else 0.4f
        for (k in 0 until childCount) getChildAt(k).isEnabled = enabled
    }
}

// The dial: a disk, the lens's distance on its left rim (∞ at the top, closest at the bottom: the
// activity's MF scale, 0 .. max), the record button at its centre. Dragged around the rim in MF
// (enabled); else it shows where AF has the lens.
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

    private val disk = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.DIAL }
    private val rim = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.EDGE; style = Paint.Style.STROKE; strokeWidth = dp(1f) }
    private val tick = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.DIM; strokeWidth = dp(1f) }
    private val minor = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.FAINT; strokeWidth = dp(0.75f) }
    private val mark = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.REC; strokeWidth = dp(2.5f); strokeCap = Paint.Cap.ROUND }
    private val label = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.DIM; textSize = dp(9.5f); typeface = Look.SANS }
    private val value = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = dp(11f); typeface = Look.SANS_BOLD; textAlign = Paint.Align.CENTER }

    // the scale: 120 degrees (closest: below left) to 240 (∞: above left), clockwise on screen
    private fun angleOf(p: Int) = Math.toRadians(120.0 + 120.0 * p / max)
    private val radius get() = min(width, height) / 2f - dp(1f)

    override fun onDraw(c: Canvas) {
        val cx = width / 2f
        val cy = height / 2f
        val r = radius
        c.drawCircle(cx, cy, r, disk)
        c.drawCircle(cx, cy, r, rim)
        // fine ticks along the scale, the marked ones longer and labelled inside the rim
        for (k in 0..24) {
            val a = Math.toRadians(120.0 + 5.0 * k)
            val ca = cos(a).toFloat()
            val sa = sin(a).toFloat()
            c.drawLine(cx + ca * (r - dp(5f)), cy + sa * (r - dp(5f)), cx + ca * (r - dp(1f)), cy + sa * (r - dp(1f)), minor)
        }
        for ((p, t) in ticks) {
            val a = angleOf(p)
            val ca = cos(a).toFloat()
            val sa = sin(a).toFloat()
            c.drawLine(cx + ca * (r - dp(10f)), cy + sa * (r - dp(10f)), cx + ca * (r - dp(1f)), cy + sa * (r - dp(1f)), tick)
            val w = label.measureText(t)
            c.drawText(t, cx + ca * (r - dp(18f)) - w / 2, cy + sa * (r - dp(18f)) + label.textSize / 3, label)
        }
        val a = angleOf(progress)
        val ca = cos(a).toFloat()
        val sa = sin(a).toFloat()
        c.drawLine(cx + ca * (r - dp(14f)), cy + sa * (r - dp(14f)), cx + ca * (r + dp(2f)), cy + sa * (r + dp(2f)), mark)
        // the distance: above the record button
        value.color = if (isEnabled) valueColor else Look.DIM
        c.drawText(valueText, cx, cy - r * 0.46f, value)
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (!isEnabled) return false
        val dx = e.x - width / 2f
        val dy = e.y - height / 2f
        if (e.actionMasked == MotionEvent.ACTION_DOWN && (hypot(dx, dy) < radius * 0.55f || dx > 0)) return false   // (the rim's left)
        var deg = Math.toDegrees(atan2(dy.toDouble(), dx.toDouble()))
        if (deg < 0) deg += 360.0
        val p = ((deg.coerceIn(120.0, 240.0) - 120.0) / 120.0 * max).roundToInt()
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

// The record button: a red ring with a glow and "REC"; recording (activated), a red square
class RecordButton(context: Context) : View(context) {
    private val glow = Paint(Paint.ANTI_ALIAS_FLAG)
    private val ring = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.REC; style = Paint.Style.STROKE; strokeWidth = dp(2.5f) }
    private val fill = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x66000000 }
    private val solid = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.REC }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Look.REC; textSize = dp(14f); typeface = Look.SANS_BOLD; textAlign = Paint.Align.CENTER; letterSpacing = 0.08f
    }

    init {
        isClickable = true
        contentDescription = "record"
    }

    override fun onSizeChanged(w: Int, h: Int, ow: Int, oh: Int) {
        val r = min(w, h) / 2f
        glow.shader = RadialGradient(w / 2f, h / 2f, r, intArrayOf(0x00FF3B30, 0x00FF3B30, 0x80FF3B30.toInt(), 0x00FF3B30),
            floatArrayOf(0f, 0.6f, 0.78f, 1f), Shader.TileMode.CLAMP)
    }

    override fun setActivated(activated: Boolean) {
        super.setActivated(activated)
        invalidate()
    }

    override fun onDraw(c: Canvas) {
        val cx = width / 2f
        val cy = height / 2f
        val r = min(width, height) / 2f
        c.drawCircle(cx, cy, r, glow)
        val inner = r * 0.74f
        c.drawCircle(cx, cy, inner, fill)
        c.drawCircle(cx, cy, inner, ring)
        if (isActivated) {
            val s = inner * 0.62f
            c.drawRoundRect(RectF(cx - s, cy - s, cx + s, cy + s), dp(5f), dp(5f), solid)
        } else {
            c.drawText("REC", cx, cy + text.textSize / 3, text)
        }
        if (isPressed) c.drawCircle(cx, cy, inner, fill)
    }

    override fun drawableStateChanged() {
        super.drawableStateChanged()
        invalidate()
    }
}

// The sound's level: a small panel, a bar a channel from -60 to 0 dBFS (green, amber past -12,
// red past -3), as a peak meter: read each screen frame (`source`: channels, dB left, dB right,
// the peaks since its last call), up at once, down at 24 dB a second, the highest held 1.5 s
class LevelMeter(context: Context) : View(context) {
    var source: (() -> DoubleArray)? = null
    var lost = false
    private var channels = 0
    private val level = doubleArrayOf(-60.0, -60.0)
    private val hold = doubleArrayOf(-60.0, -60.0)
    private val holdUntil = longArrayOf(0, 0)
    private var lastNs = 0L
    private val panel = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.PANEL }
    private val edge = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.EDGE; style = Paint.Style.STROKE; strokeWidth = dp(0.75f) }
    private val bar = Paint()
    private val track = Paint().apply { color = 0x26FFFFFF }
    private val mark = Paint().apply { color = Look.FAINT; strokeWidth = dp(0.75f) }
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
        channels = v[0].toInt()
        for (c in 0..1) {
            val peak = v[1 + c].coerceIn(-60.0, 0.0)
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
        val box = RectF(0f, 0f, w, h)
        c.drawRoundRect(box, dp(10f), dp(10f), panel)
        c.drawRoundRect(box, dp(10f), dp(10f), edge)
        val top = dp(8f)
        val bottom = h - dp(16f)
        fun y(db: Double) = (bottom - (bottom - top) * ((db + 60) / 60).coerceIn(0.0, 1.0)).toFloat()
        val n = if (channels >= 2) 2 else 1
        val bw = dp(5f)
        val span = bw * n + dp(3f) * (n - 1)
        for (db in listOf(-6.0, -12.0, -20.0, -40.0)) c.drawLine(dp(4f), y(db), w - dp(4f), y(db), mark)
        for (k in 0 until n) {
            val x = (w - span) / 2 + k * (bw + dp(3f))
            c.drawRect(x, top, x + bw, bottom, track)
            val d = level[k]
            bar.color = if (d > -3) Look.REC else if (d > -12) Look.WARN else Look.GOOD
            c.drawRect(x, y(d), x + bw, bottom, bar)
            bar.color = if (hold[k] > -3) Look.REC else Look.TEXT
            if (hold[k] > -59) c.drawRect(x, y(hold[k]) - dp(1f), x + bw, y(hold[k]) + dp(1f), bar)
        }
        label.color = if (lost) Look.WARN else Look.DIM
        c.drawText(if (n == 2) "L R" else "♪", w / 2, h - dp(4f), label)
    }
}

// The layer: every control, laid out for portrait or landscape; its picker and messages
class Hud(context: Context, attrs: AttributeSet? = null) : ViewGroup(context, attrs) {
    // the status line (a tap: the recording's details below it)
    val status = TextView(context).apply {
        textSize = 10.5f
        typeface = Look.SANS
        fontFeatureSettings = "tnum"
        letterSpacing = 0.03f
        setTextColor(Look.TEXT)
        gravity = Gravity.CENTER
        setPadding(dpi(14f), dpi(5f), dpi(14f), dpi(5f))
        background = panelDrawable(this, 13f)
    }
    private val details = TextView(context).apply {
        visibility = GONE
        textSize = 9.5f
        typeface = Look.SANS
        fontFeatureSettings = "tnum"
        setTextColor(Look.DIM)
        gravity = Gravity.CENTER
        setPadding(dpi(12f), dpi(4f), dpi(12f), dpi(4f))
        background = panelDrawable(this, 11f)
    }
    private var detailsOpen = false
    val lenses = Chips(context)
    val meter = LevelMeter(context).apply { visibility = GONE }
    val format = Pill(context, "FORMAT")
    val fps = Pill(context, "FPS")
    val shutter = Pill(context, "SHUTTER")
    val iso = Pill(context, "ISO")
    val lock = Toggle(context, "AE·WB LOCK")
    val codec = Pill(context, "CODEC")
    val sound = Toggle(context, "SOUND")
    val dng = Toggle(context, "DNG LJ92")
    val focusModes = Pill(context, "FOCUS")
    val files = TextView(context).apply {
        text = "FILES ›"
        pillText()
        setTextColor(Look.TEXT)
        background = panelDrawable(this, 14f)
    }
    val focus = FocusScale(context)
    val record = RecordButton(context)
    val still = ImageButton(context).apply { background = context.getDrawable(R.drawable.still_button); contentDescription = "still" }
    private val leftStack: List<View> = listOf(fps, shutter, iso, lock)
    private val topStack: List<View> = listOf(format, codec)
    private val bottomStack: List<View> = listOf(focusModes, sound, dng, files)

    private val scrim = View(context).apply { visibility = GONE; setOnClickListener { closePicker() } }
    private val pickerList = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
    private val picker = ScrollView(context).apply {
        visibility = GONE
        background = panelDrawable(this, 12f, 0xD9101216.toInt())
        isVerticalScrollBarEnabled = false
        addView(pickerList)
    }
    private var pickerFor: Pill? = null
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
    private var insetPortrait = IntArray(4)   // left, top, right, bottom: the screen's (system bars, cutout)
    var focusShown = true
        set(v) { field = v; focusModes.visibility = if (v) VISIBLE else GONE; requestLayout() }

    init {
        clipChildren = false
        focusModes.items = listOf("AF-C", "AF-S", "MF")
        for (v in listOf(focus, status, details, lenses, meter) + leftStack + topStack + bottomStack + listOf(record, still)) addView(v)
        for (p in listOf(format, fps, shutter, iso, codec, focusModes)) p.opener = { openPicker(it) }
        status.setOnClickListener {
            detailsOpen = !detailsOpen
            details.visibility = if (detailsOpen && details.text.isNotEmpty()) VISIBLE else GONE
        }
        addView(scrim)
        addView(picker)
        addView(note)
    }

    // The status line and the details under it (shown when the line is tapped)
    fun setStatus(line: CharSequence, more: CharSequence) {
        status.text = line
        details.text = more
        val show = detailsOpen && more.isNotEmpty()
        if ((details.visibility == VISIBLE) != show) {
            details.visibility = if (show) VISIBLE else GONE
            requestLayout()
        }
    }

    // The sound's meter shown or not (channels 0: off; its levels it reads itself)
    fun setSound(channels: Int, lost: Boolean) {
        val show = channels > 0
        if ((meter.visibility == VISIBLE) != show) {
            meter.visibility = if (show) VISIBLE else GONE
            requestLayout()
        }
        meter.lost = lost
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

    fun turnTo(t: Int) {
        if (t == turn) return
        turn = t
        closePicker()
        animate().alpha(0f).setDuration(90).withEndAction {
            rotation = t.toFloat()
            landscape = t != 0
            lenses.orientation = if (landscape) LinearLayout.VERTICAL else LinearLayout.HORIZONTAL
            requestLayout()
            animate().alpha(1f).setDuration(140).start()
        }.start()
    }

    fun setInsets(left: Int, top: Int, right: Int, bottom: Int) {
        insetPortrait = intArrayOf(left, top, right, bottom)
        requestLayout()
    }

    // the screen's insets, in the layer's own coordinates (as turned)
    private fun insets(): IntArray {
        val (l, t, r, b) = insetPortrait.toList()
        return when (turn) {
            90 -> intArrayOf(t, r, b, l)    // turned clockwise: its top is the screen's right...
            -90 -> intArrayOf(b, l, t, r)
            else -> intArrayOf(l, t, r, b)
        }
    }

    fun message(text: String) {
        removeCallbacks(hideNote)
        note.text = text
        note.alpha = 1f
        note.visibility = VISIBLE
        requestLayout()
        postDelayed(hideNote, 2400)
    }

    private fun openPicker(p: Pill) {
        pickerFor = p
        pickerList.removeAllViews()
        p.items.forEachIndexed { k, item ->
            val t = TextView(context)
            t.text = item
            t.textSize = 12f
            t.typeface = Look.SANS
            t.setTextColor(if (k == p.selection) Look.ON_TEXT else Look.TEXT)
            if (k == p.selection) t.background = panelDrawable(t, 8f, Look.ON, Look.ON)
            t.setPadding(dpi(12f), dpi(7f), dpi(12f), dpi(7f))
            t.setOnClickListener { closePicker(); p.choose(k) }
            pickerList.addView(t, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT))
        }
        scrim.visibility = VISIBLE
        picker.visibility = VISIBLE
        requestLayout()
        picker.post { pickerList.getChildAt(p.selection.coerceAtLeast(0))?.let { picker.scrollTo(0, it.top - picker.height / 3) } }
    }

    fun closePicker() {
        pickerFor = null
        scrim.visibility = GONE
        picker.visibility = GONE
    }

    // --- measuring and placing ---

    private fun dial(w: Int, h: Int) = if (landscape) min(dpi(230f), h - dpi(96f)) else min(dpi(230f), w - dpi(110f))

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        // the screen's size; turned, the layer's sides swap (the parent centres it, the rotation
        // lays it over the screen)
        val sw = MeasureSpec.getSize(widthMeasureSpec)
        val sh = MeasureSpec.getSize(heightMeasureSpec)
        val w = if (landscape) sh else sw
        val h = if (landscape) sw else sh
        setMeasuredDimension(w, h)
        val ins = insets()
        val m = dpi(10f)
        val inner = w - ins[0] - ins[2] - 2 * m
        val any = MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED)
        fun at(v: View, width: Int, height: Int) = v.measure(MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY), MeasureSpec.makeMeasureSpec(height, MeasureSpec.EXACTLY))
        status.measure(MeasureSpec.makeMeasureSpec(inner, MeasureSpec.AT_MOST), any)
        details.measure(MeasureSpec.makeMeasureSpec(inner, MeasureSpec.AT_MOST), any)
        for (v in listOf<View>(lenses, note) + leftStack + topStack + bottomStack) v.measure(any, any)
        val d = dial(w, h)
        at(focus, d, d)
        at(record, dpi(78f), dpi(78f))
        at(still, dpi(40f), dpi(40f))
        at(meter, dpi(26f), dpi(110f))
        at(scrim, w, h)
        picker.measure(MeasureSpec.makeMeasureSpec(dpi(220f), MeasureSpec.AT_MOST), MeasureSpec.makeMeasureSpec((h * 0.6f).toInt(), MeasureSpec.AT_MOST))
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        val w = r - l
        val h = b - t
        val ins = insets()
        val m = dpi(10f)
        val gap = dpi(6f)
        val left = ins[0] + m
        val right = w - ins[2] - m
        val top = ins[1] + m
        val bottom = h - ins[3] - m
        fun place(v: View, x: Int, y: Int) = v.layout(x, y, x + v.measuredWidth, y + v.measuredHeight)
        // a column of views from (x, y) down; alignRight: x is its right edge
        fun column(views: List<View>, x: Int, y0: Int, alignRight: Boolean): Int {
            var y = y0
            for (v in views) {
                if (v.visibility == GONE) continue
                place(v, if (alignRight) x - v.measuredWidth else x, y)
                y += v.measuredHeight + gap
            }
            return y - gap
        }
        fun height(views: List<View>) = views.filter { it.visibility != GONE }.let { vs -> vs.sumOf { it.measuredHeight } + gap * (vs.size - 1).coerceAtLeast(0) }

        place(status, (w - status.measuredWidth) / 2, top)
        var below = top + status.measuredHeight
        if (details.visibility == VISIBLE) {
            place(details, (w - details.measuredWidth) / 2, below + gap)
            below += gap + details.measuredHeight
        }
        val d = focus.measuredWidth
        if (landscape) {
            // left: the lenses (top), the sound's meter, the exposure (bottom)
            place(lenses, left, below + dpi(10f))
            place(meter, left + lenses.measuredWidth + gap, below + dpi(10f))
            column(leftStack, left, bottom - height(leftStack), false)
            // right: the dial (its centre a thumb from the edge), the pills above and below it
            val cx = right - d / 2
            val cy = (below + bottom) / 2 + dpi(6f)
            place(focus, cx - d / 2, cy - d / 2)
            column(topStack, right, below + dpi(10f), true)
            column(bottomStack, right, bottom - height(bottomStack), true)
            place(record, cx - record.measuredWidth / 2, cy - record.measuredHeight / 2)
            place(still, cx + dpi(56f) - still.measuredWidth / 2, cy - still.measuredHeight / 2)
        } else {
            // top: the lenses under the status, the meter beside them
            place(lenses, left, below + dpi(10f))
            place(meter, right - meter.measuredWidth, below + dpi(10f))
            // bottom: the dial in the middle, the pills in two columns above it
            val cx = w / 2
            val cy = bottom - d / 2
            place(focus, cx - d / 2, cy - d / 2)
            place(record, cx - record.measuredWidth / 2, cy - record.measuredHeight / 2)
            place(still, cx + dpi(56f) - still.measuredWidth / 2, cy - still.measuredHeight / 2)
            val stacksBottom = cy - d / 2 - dpi(10f)
            column(leftStack, left, stacksBottom - height(leftStack), false)
            val rightStack = topStack + bottomStack
            column(rightStack, right, stacksBottom - height(rightStack), true)
        }
        scrim.layout(0, 0, w, h)
        pickerFor?.let { p ->
            // beside its pill: above it if there's room, else below; within the layer
            val px = (if (p.left > w / 2) p.right - picker.measuredWidth else p.left).coerceIn(left, right - picker.measuredWidth)
            val above = p.top - gap - picker.measuredHeight
            val py = if (above >= top) above else (p.bottom + gap).coerceAtMost(bottom - picker.measuredHeight)
            place(picker, px, py)
        }
        place(note, (w - note.measuredWidth) / 2, below + dpi(14f))
    }

    // (touches the controls don't take go on to the preview below)
    override fun onInterceptTouchEvent(ev: MotionEvent) = false
}
