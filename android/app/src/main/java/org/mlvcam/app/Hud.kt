// The camera screen's controls: one layer over the preview, upright as the phone is held. The
// activity stays portrait (the preview and the camera session never restart, a recording goes on
// through a turn): this layer alone turns, laid out for portrait or landscape. Frosted panels,
// pills that open their choices inside the layer (a Spinner's popup wouldn't turn), chips, toggles,
// the focus scale (a ruler; in landscape an arc around the record button), messages.
//
// SPDX-License-Identifier: GPL-2.0-or-later
package org.mlvcam.app

import android.content.Context
import android.content.res.ColorStateList
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.StateListDrawable
import android.text.SpannableStringBuilder
import android.text.Spanned
import android.text.style.ForegroundColorSpan
import android.text.style.RelativeSizeSpan
import android.text.style.StyleSpan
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
    const val PANEL = 0x8C0E1014.toInt()      // frosted: dark, ~55%
    const val EDGE = 0x26FFFFFF                // its hairline edge
    const val TEXT = 0xFFFFFFFF.toInt()
    const val DIM = 0x99FFFFFF.toInt()
    const val ON = 0xF2FFFFFF.toInt()          // a chosen chip, a toggle on: light
    const val ON_TEXT = 0xFF101214.toInt()
    const val REC = 0xFFE53935.toInt()
    const val WARN = 0xFFFFB300.toInt()
    const val GOOD = 0xFF4CDB4C.toInt()
    val MONO: Typeface = Typeface.MONOSPACE
    val SANS: Typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
}

fun View.dp(v: Float) = v * resources.displayMetrics.density
fun View.dpi(v: Float) = dp(v).roundToInt()

fun panelDrawable(v: View, radius: Float, fill: Int = Look.PANEL, edge: Int = Look.EDGE): GradientDrawable =
    GradientDrawable().apply {
        setColor(fill)
        cornerRadius = v.dp(radius)
        setStroke(max(1, v.dpi(0.75f)), edge)
    }

// A choice: its label and value on a pill; a tap opens its choices in the layer
class Pill(context: Context, private val label: String) : TextView(context) {
    var items: List<String> = emptyList()
        set(v) { field = v; refresh() }
    var selection = -1
        private set
    var onSelect: ((Int) -> Unit)? = null
    var opener: ((Pill) -> Unit)? = null

    init {
        background = panelDrawable(this, 18f)
        setTextColor(Look.TEXT)
        textSize = 12f
        typeface = Look.SANS
        gravity = Gravity.CENTER
        isSingleLine = true
        setPadding(dpi(12f), 0, dpi(12f), 0)
        minHeight = dpi(34f)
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
        val s = SpannableStringBuilder(label)
        s.setSpan(ForegroundColorSpan(Look.DIM), 0, s.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        s.setSpan(RelativeSizeSpan(0.78f), 0, s.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        s.append("  ")
        val at = s.length
        s.append(items.getOrNull(selection) ?: "–")
        s.setSpan(StyleSpan(Typeface.BOLD), at, s.length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        text = s
    }

    override fun setEnabled(enabled: Boolean) {
        super.setEnabled(enabled)
        alpha = if (enabled) 1f else 0.4f
    }
}

// Several at once, one of them chosen (lenses; AF-C / AF-S / MF)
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
            t.textSize = 12f
            t.typeface = Look.SANS
            t.gravity = Gravity.CENTER
            t.minWidth = dpi(42f)
            t.minHeight = dpi(34f)
            t.setPadding(dpi(10f), 0, dpi(10f), 0)
            t.background = StateListDrawable().apply {
                addState(intArrayOf(android.R.attr.state_activated), panelDrawable(t, 18f, Look.ON, Look.ON))
                addState(intArrayOf(), panelDrawable(t, 18f))
            }
            t.setTextColor(ColorStateList(arrayOf(intArrayOf(android.R.attr.state_activated), intArrayOf()), intArrayOf(Look.ON_TEXT, Look.TEXT)))
            t.isActivated = k == selection
            t.setOnClickListener {
                if (!isEnabled || k == selection) return@setOnClickListener
                setSelection(k)
                onSelect?.invoke(k)
            }
            val lp = LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT)
            lp.setMargins(dpi(3f), dpi(3f), dpi(3f), dpi(3f))
            addView(t, lp)
        }
    }

    override fun setEnabled(enabled: Boolean) {
        super.setEnabled(enabled)
        alpha = if (enabled) 1f else 0.4f
        for (k in 0 until childCount) getChildAt(k).isEnabled = enabled
    }
}

// On or off: a pill, light when on (a CheckBox: isChecked and its listener as before)
class Toggle(context: Context, label: String) : CheckBox(context) {
    init {
        text = label
        buttonDrawable = null
        textSize = 12f
        typeface = Look.SANS
        gravity = Gravity.CENTER
        isSingleLine = true
        minHeight = dpi(34f)
        minimumHeight = dpi(34f)
        setPadding(dpi(12f), 0, dpi(12f), 0)
        background = StateListDrawable().apply {
            addState(intArrayOf(android.R.attr.state_checked), panelDrawable(this@Toggle, 18f, Look.ON, Look.ON))
            addState(intArrayOf(), panelDrawable(this@Toggle, 18f))
        }
        setTextColor(ColorStateList(arrayOf(intArrayOf(android.R.attr.state_checked), intArrayOf()), intArrayOf(Look.ON_TEXT, Look.TEXT)))
    }

    override fun setEnabled(enabled: Boolean) {
        super.setEnabled(enabled)
        alpha = if (enabled) 1f else 0.4f
    }
}

// The lens's distance: 0 (closest) .. max (∞), as the activity's MF scale. A ruler (closest on the
// left), or an arc on the left of a point (the record button's centre: ∞ at the top, closest at
// the bottom). Dragged in MF (enabled); else it shows where AF has the lens.
class FocusScale(context: Context) : View(context) {
    var arc = false
        set(v) { field = v; invalidate() }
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

    private val line = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.DIM; strokeWidth = dp(1.5f); style = Paint.Style.STROKE }
    private val mark = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.TEXT; strokeWidth = dp(3f); strokeCap = Paint.Cap.ROUND }
    private val label = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.DIM; textSize = dp(10f); typeface = Look.MONO }
    private val value = Paint(Paint.ANTI_ALIAS_FLAG).apply { textSize = dp(13f); typeface = Typeface.create(Look.MONO, Typeface.BOLD) }
    private val panel = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.PANEL }
    private val panelEdge = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.EDGE; style = Paint.Style.STROKE; strokeWidth = dp(0.75f) }

    // the arc: from 120 degrees (closest: below left) to 240 (∞: above left), clockwise on screen
    private fun angleOf(p: Int) = Math.toRadians(120.0 + 120.0 * p / max)
    private val radius get() = min(width, height) / 2f - dp(26f)
    private val pad get() = dp(14f)

    override fun onDraw(c: Canvas) {
        value.color = if (isEnabled) valueColor else Look.DIM
        if (arc) drawArc(c) else drawRuler(c)
    }

    private fun drawRuler(c: Canvas) {
        c.drawRoundRect(RectF(0f, 0f, width.toFloat(), height.toFloat()), dp(14f), dp(14f), panel)
        c.drawRoundRect(RectF(0f, 0f, width.toFloat(), height.toFloat()), dp(14f), dp(14f), panelEdge)
        val vw = dp(64f)   // the value, on the left
        c.drawText(valueText, pad, height / 2f + value.textSize / 3, value)
        val x0 = pad + vw; val x1 = width - pad; val y = height * 0.38f
        c.drawLine(x0, y, x1, y, line)
        var lastEnd = -1e9f
        for ((p, t) in ticks.sortedBy { it.first }) {
            val x = x0 + (x1 - x0) * p / max
            c.drawLine(x, y - dp(4f), x, y + dp(4f), line)
            val w = label.measureText(t)
            val lx = (x - w / 2).coerceIn(x0 - dp(4f), x1 - w)
            if (lx < lastEnd + dp(5f)) continue   // (too close to the last: its tick alone)
            c.drawText(t, lx, y + dp(18f), label)
            lastEnd = lx + w
        }
        val x = x0 + (x1 - x0) * progress / max
        c.drawLine(x, y - dp(9f), x, y + dp(9f), mark)
    }

    private fun drawArc(c: Canvas) {
        val cx = width / 2f; val cy = height / 2f; val r = radius
        val box = RectF(cx - r, cy - r, cx + r, cy + r)
        c.drawArc(box, 120f, 120f, false, line)
        for ((p, t) in ticks) {
            val a = angleOf(p)
            val ca = cos(a).toFloat(); val sa = sin(a).toFloat()
            c.drawLine(cx + ca * (r - dp(5f)), cy + sa * (r - dp(5f)), cx + ca * (r + dp(5f)), cy + sa * (r + dp(5f)), line)
            val w = label.measureText(t)
            c.drawText(t, cx + ca * (r + dp(10f)) - w * (if (ca < -0.5f) 1f else 0.5f), cy + sa * (r + dp(10f)) + label.textSize / 3, label)
        }
        val a = angleOf(progress)
        val ca = cos(a).toFloat(); val sa = sin(a).toFloat()
        c.drawLine(cx + ca * (r - dp(10f)), cy + sa * (r - dp(10f)), cx + ca * (r + dp(10f)), cy + sa * (r + dp(10f)), mark)
        // the value: above the record button
        val w = value.measureText(valueText)
        c.drawText(valueText, cx - w / 2 + dp(6f), cy - r * 0.72f, value)
    }

    override fun onTouchEvent(e: MotionEvent): Boolean {
        if (!isEnabled) return false
        val p = if (arc) {
            val dx = e.x - width / 2f
            val dy = e.y - height / 2f
            if (e.actionMasked == MotionEvent.ACTION_DOWN && hypot(dx, dy) < radius * 0.55f) return false   // (the record button's)
            var deg = Math.toDegrees(atan2(dy.toDouble(), dx.toDouble()))
            if (deg < 0) deg += 360.0
            ((deg.coerceIn(120.0, 240.0) - 120.0) / 120.0 * max).roundToInt()
        } else {
            val x0 = pad + dp(64f); val x1 = width - pad
            ((e.x - x0) / (x1 - x0) * max).roundToInt()
        }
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

// The layer: every control, laid out for portrait or landscape; its picker and messages
class Hud(context: Context, attrs: AttributeSet? = null) : ViewGroup(context, attrs) {
    val status = TextView(context).apply {
        typeface = Look.MONO
        textSize = 10.5f
        setTextColor(Look.TEXT)
        setLineSpacing(0f, 1.1f)
        setPadding(dpi(12f), dpi(8f), dpi(12f), dpi(8f))
        background = panelDrawable(this, 14f)
    }
    val lenses = Chips(context)
    val format = Pill(context, "FORMAT")
    val fps = Pill(context, "FPS")
    val shutter = Pill(context, "SHUTTER")
    val iso = Pill(context, "ISO")
    val lock = Toggle(context, "AE·WB LOCK")
    val codec = Pill(context, "CODEC")
    val sound = Toggle(context, "SOUND")
    val dng = Toggle(context, "DNG LJ92")
    val focusModes = Chips(context)
    val focus = FocusScale(context)
    val files = TextView(context).apply {
        text = "FILES"
        textSize = 11f
        typeface = Look.SANS
        setTextColor(Look.TEXT)
        gravity = Gravity.CENTER
        background = panelDrawable(this, 28f)
    }
    val still = ImageButton(context).apply { background = context.getDrawable(R.drawable.still_button); contentDescription = "still" }
    val record = ImageButton(context).apply { background = context.getDrawable(R.drawable.rec_button); contentDescription = "record" }
    private val pills: List<View> = listOf(format, fps, shutter, iso, lock, codec, sound, dng)

    // the choices of a pill, and messages
    private val scrim = View(context).apply { visibility = GONE; setOnClickListener { closePicker() } }
    private val pickerList = LinearLayout(context).apply { orientation = LinearLayout.VERTICAL }
    private val picker = ScrollView(context).apply {
        visibility = GONE
        background = panelDrawable(this, 14f, 0xE6101216.toInt())
        isVerticalScrollBarEnabled = false
        addView(pickerList)
    }
    private var pickerFor: Pill? = null
    private val note = TextView(context).apply {
        visibility = GONE
        typeface = Look.SANS
        textSize = 13f
        setTextColor(Look.TEXT)
        gravity = Gravity.CENTER
        setPadding(dpi(14f), dpi(8f), dpi(14f), dpi(8f))
        background = panelDrawable(this, 16f, 0xE6101216.toInt())
    }
    private val hideNote = Runnable { note.animate().alpha(0f).setDuration(250).withEndAction { note.visibility = GONE }.start() }

    var landscape = false
        private set
    private var turn = 0   // the layer's rotation: 0, 90 or -90
    private var insetPortrait = IntArray(4)   // left, top, right, bottom: the screen's (system bars, cutout)
    var focusShown = true
        set(v) { field = v; focusModes.visibility = if (v) VISIBLE else GONE; focus.visibility = if (v) VISIBLE else GONE }

    init {
        clipChildren = false
        focusModes.items = listOf("AF-C", "AF-S", "MF")
        for (v in listOf(status, lenses) + pills + listOf(focusModes, focus, files, still, record)) addView(v)
        for (p in listOf(format, fps, shutter, iso, codec)) (p as Pill).opener = { openPicker(it) }
        addView(scrim)
        addView(picker)
        addView(note)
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
            focus.arc = landscape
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
            t.textSize = 14f
            t.typeface = Look.SANS
            t.setTextColor(if (k == p.selection) Look.ON_TEXT else Look.TEXT)
            if (k == p.selection) t.background = panelDrawable(t, 10f, Look.ON, Look.ON)
            t.setPadding(dpi(14f), dpi(10f), dpi(14f), dpi(10f))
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

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        // the screen's size; turned, the layer's sides swap (the parent centres it, the rotation
        // lays it over the screen)
        val sw = MeasureSpec.getSize(widthMeasureSpec)
        val sh = MeasureSpec.getSize(heightMeasureSpec)
        val w = if (landscape) sh else sw
        val h = if (landscape) sw else sh
        setMeasuredDimension(w, h)
        val ins = insets()
        val m = dpi(12f)
        val inner = w - ins[0] - ins[2] - 2 * m
        val any = MeasureSpec.makeMeasureSpec(0, MeasureSpec.UNSPECIFIED)
        fun at(v: View, width: Int, height: Int) = v.measure(MeasureSpec.makeMeasureSpec(width, MeasureSpec.EXACTLY), MeasureSpec.makeMeasureSpec(height, MeasureSpec.EXACTLY))
        val side = dpi(224f)   // landscape: the record column
        status.measure(MeasureSpec.makeMeasureSpec(inner, MeasureSpec.EXACTLY), any)
        for (v in listOf<View>(lenses, focusModes, note) + pills) v.measure(any, any)
        at(record, dpi(76f), dpi(76f))
        at(still, dpi(48f), dpi(48f))
        at(files, dpi(52f), dpi(52f))
        if (landscape) at(focus, side, side)
        else at(focus, inner - focusModes.measuredWidth - dpi(8f), dpi(52f))
        at(scrim, w, h)
        picker.measure(MeasureSpec.makeMeasureSpec(dpi(240f), MeasureSpec.AT_MOST), MeasureSpec.makeMeasureSpec((h * 0.6f).toInt(), MeasureSpec.AT_MOST))
    }

    override fun onLayout(changed: Boolean, l: Int, t: Int, r: Int, b: Int) {
        val w = r - l
        val h = b - t
        val ins = insets()
        val m = dpi(12f)
        val gap = dpi(8f)
        val left = ins[0] + m
        val right = w - ins[2] - m
        val top = ins[1] + m
        val bottom = h - ins[3] - m
        fun place(v: View, x: Int, y: Int) = v.layout(x, y, x + v.measuredWidth, y + v.measuredHeight)
        place(status, left, top)
        val statusBottom = top + status.measuredHeight
        if (!landscape) {
            // from the bottom up: the capture row, focus, the pills, the lenses
            val rowY = bottom - record.measuredHeight
            place(record, (w - record.measuredWidth) / 2, rowY)
            place(files, left + (w / 2 - left) / 2 - files.measuredWidth / 2, rowY + (record.measuredHeight - files.measuredHeight) / 2)
            place(still, w / 2 + (right - w / 2) / 2 - still.measuredWidth / 2, rowY + (record.measuredHeight - still.measuredHeight) / 2)
            var y = rowY - gap
            if (focusShown) {
                y -= focus.measuredHeight
                place(focusModes, left - dpi(3f), y + (focus.measuredHeight - focusModes.measuredHeight) / 2)
                place(focus, right - focus.measuredWidth, y)
                y -= gap
            }
            y = flow(pills, left, right, y, upward = true)
            place(lenses, (w - lenses.measuredWidth) / 2, y - gap - lenses.measuredHeight)
        } else {
            // the record column on the right: the AF modes, the arc around record, still and files
            val side = focus.measuredWidth
            val cx = right - side / 2
            var y = statusBottom + gap
            if (focusShown) {
                place(focusModes, cx - focusModes.measuredWidth / 2, y)
                y += focusModes.measuredHeight
            }
            val cy = (y + bottom) / 2
            place(focus, cx - side / 2, cy - side / 2)
            place(record, cx - record.measuredWidth / 2, cy - record.measuredHeight / 2)
            val sx = cx + dpi(70f)
            place(still, sx - still.measuredWidth / 2, cy - dpi(58f) - still.measuredHeight / 2)
            place(files, sx - files.measuredWidth / 2, cy + dpi(58f) - files.measuredHeight / 2)
            // the pills along the bottom, left of the column; the lenses down the left
            val pillsTop = flow(pills, left, right - side - gap, bottom, upward = true)
            place(lenses, left - dpi(3f), (statusBottom + pillsTop) / 2 - lenses.measuredHeight / 2)
        }
        scrim.layout(0, 0, w, h)
        pickerFor?.let { p ->
            // by its pill: above it if there's room, else below; within the layer
            val px = (p.left).coerceIn(left, right - picker.measuredWidth)
            val above = p.top - gap - picker.measuredHeight
            val py = if (above >= top) above else (p.bottom + gap).coerceAtMost(bottom - picker.measuredHeight)
            place(picker, px, py)
        }
        place(note, (w - note.measuredWidth) / 2, statusBottom + gap)
    }

    // Views in rows from `x0` to `x1`; upward: the last row's bottom at `edge` (rows stacked up), else
    // the first row's top. Returns the far edge (the top of the highest row, upward).
    private fun flow(views: List<View>, x0: Int, x1: Int, edge: Int, upward: Boolean): Int {
        val gap = dpi(6f)
        val rows = mutableListOf(mutableListOf<View>())
        var x = x0
        for (v in views) {
            if (v.visibility == GONE) continue
            if (x + v.measuredWidth > x1 && rows.last().isNotEmpty()) {
                rows.add(mutableListOf())
                x = x0
            }
            rows.last().add(v)
            x += v.measuredWidth + gap
        }
        val rowH = views.maxOf { it.measuredHeight }
        var y = if (upward) edge - rows.size * rowH - (rows.size - 1) * gap else edge
        for (row in rows) {
            var rx = x0
            for (v in row) {
                v.layout(rx, y, rx + v.measuredWidth, y + v.measuredHeight)
                rx += v.measuredWidth + gap
            }
            y += rowH + gap
        }
        return if (upward) edge - rows.size * rowH - (rows.size - 1) * gap else y - gap
    }

    // (touches the controls don't take go on to the preview below)
    override fun onInterceptTouchEvent(ev: MotionEvent) = false
}
