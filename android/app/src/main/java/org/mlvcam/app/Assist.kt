// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The exposure aids and scopes, all from the raw frames (core/scope: what is recorded, not the
// camera's processed preview): zebras or false colour over the preview (PreviewView's shader, from
// the frames' overlay), focus peaking (the same shader, from the camera's preview picture: the
// edges' strength is the lens's focus, which the raw frame's cells are too coarse for), and one scope in a corner (a tap on it: the next): the histogram, the
// waveform, the RGB parade or the vectorscope. The Assist panel chooses them.
package org.mlvcam.app

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.view.Gravity
import android.view.View
import android.widget.LinearLayout
import android.widget.TextView
import kotlin.math.ln
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sqrt

object Assist {
    // core/scope's What
    const val OVERLAY = 1
    const val HISTOGRAM = 2
    const val WAVEFORM = 4
    const val PARADE = 8
    const val VECTOR = 16
    // core/scope's sizes
    const val STOPS = 12
    const val BINS = 120
    const val COLS = 256
    const val LEVELS = 120
    const val VEC = 128

    // the aids: none, zebras, false colour
    val AIDS = listOf("Off", "Zebras", "False colour")
    // zebras from: of the white level, linear (the last: only the clipped)
    val ZEBRAS = listOf("95%", "98%", "Clipped")
    val ZEBRA_AT = floatArrayOf(0.95f, 0.98f, 0.985f)
    // focus peaking: off or its colour; its level (the edge's strength it starts at: Low marks only
    // the crispest, High more of them)
    val PEAKING = listOf("Off", "Red", "Green", "Yellow", "White")
    val PEAK_RGB = arrayOf(floatArrayOf(0f, 0f, 0f), floatArrayOf(1f, 0.15f, 0.1f), floatArrayOf(0.2f, 1f, 0.2f),
        floatArrayOf(1f, 0.92f, 0f), floatArrayOf(1f, 1f, 1f))
    val PEAK_LEVELS = listOf("Low", "Mid", "High")
    val PEAK_AT = floatArrayOf(1.4f, 1.0f, 0.7f)
    // middle grey, stops under the clip (false colour's green, the scopes' grey line)
    val GREYS = listOf("2½", "3½", "4½")
    val GREY_AT = floatArrayOf(-2.5f, -3.5f, -4.5f)
    // the scope: none, histogram, waveform, parade, vectorscope
    val SCOPES = listOf("Off", "Histo", "Wave", "Parade", "Vector")
    val SCOPE_WHAT = intArrayOf(0, HISTOGRAM, WAVEFORM, PARADE, VECTOR)
    // the grid over the recorded frame: none, thirds, golden (the phi grid), the diagonals, the
    // safe areas (90% action, 80% title), the golden spiral (a tap on it again: turned, four ways)
    val GRIDS = listOf("Off", "Thirds", "Golden", "Diagonal", "Safe", "Spiral")
    const val SPIRAL = 5
    // the magnifier (a long press on the picture): from the RAW (the GPU demosaics it) or Android's
    // (the camera's processed picture, zoomed)
    val MAGNIFIERS = listOf("RAW (GPU)", "Android")

}

// The Assist panel: the aid (off, zebras, false colour), where zebras start, middle grey, the scope,
// focus peaking and its level, the magnifier, the grid. Portrait: a column; landscape (`landscape`): two, the exposure's left,
// the rest right (one column is taller than the screen's height there)
class AssistPanel(context: Context) : LinearLayout(context) {
    var done: (() -> Unit)? = null
    var changed: ((Choices) -> Unit)? = null
    // (all of them, as chosen)
    data class Choices(val aid: Int, val zebra: Int, val grey: Int, val scope: Int, val grid: Int, val spiral: Int,
                       val magnifier: Int, val peaking: Int, val peakLevel: Int)
    private var aid = 0
    private var zebra = 1
    private var grey = 1
    private var scope = 0
    private var grid = 0
    private var spiral = 0   // (the spiral's way: 0..3)
    private var magnifier = 0
    private var peaking = 0
    private var peakLevel = 1
    private val rows = mutableListOf<Pair<List<TextView>, () -> Int>>()
    // each row: its name and its choices, together (laid out in one column or two)
    private val groups = mutableListOf<LinearLayout>()
    private val body = LinearLayout(context)
    private val columns = List(2) { LinearLayout(context).apply { orientation = VERTICAL } }
    var landscape = false
        set(v) { if (v != field || body.childCount == 0) { field = v; arrange() } }

    init {
        orientation = VERTICAL
        background = panelDrawable(this, 16f, 0xB3000000.toInt())
        setPadding(dpi(16f), dpi(12f), dpi(16f), dpi(8f))
        isClickable = true
        addView(panelTitle(context, "Assist"))
        addView(body)
        row("Exposure", Assist.AIDS, { aid }) { aid = it }
        row("Zebras from", Assist.ZEBRAS, { zebra }) { zebra = it }
        row("Middle grey, stops under clip", Assist.GREYS, { grey }) { grey = it }
        row("Scope (a tap on it: the next)", Assist.SCOPES, { scope }) { scope = it }
        row("Focus peaking", Assist.PEAKING, { peaking }) { peaking = it }
        row("Peaking level", Assist.PEAK_LEVELS, { peakLevel }) { peakLevel = it }
        row("Magnifier (a long press on the picture)", Assist.MAGNIFIERS, { magnifier }) { magnifier = it }
        row("Grid (Spiral again: turned)", Assist.GRIDS, { grid }, { if (it == Assist.SPIRAL) spiral = (spiral + 1) % 4 }) { grid = it }
        addView(panelDone(context) { done?.invoke() })
        arrange()
    }

    // the rows in one column (portrait) or two side by side, the exposure's left, focus's and the grid right (landscape)
    private fun arrange() {
        body.removeAllViews()
        for (c in columns) c.removeAllViews()
        for (g in groups) (g.parent as? android.view.ViewGroup)?.removeView(g)
        if (!landscape) {
            body.orientation = VERTICAL
            for (g in groups) body.addView(g, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT))
        } else {
            body.orientation = HORIZONTAL
            val half = (groups.size + 1) / 2
            groups.forEachIndexed { i, g -> columns[if (i < half) 0 else 1].addView(g, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT)) }
            body.addView(columns[0], LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f).apply { marginEnd = dpi(8f) })
            body.addView(columns[1], LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f).apply { marginStart = dpi(8f) })
        }
    }

    // (`again`: a tap on the chosen one; nothing if not given)
    private fun row(name: String, labels: List<String>, now: () -> Int, again: ((Int) -> Unit)? = null, pick: (Int) -> Unit) {
        val group = LinearLayout(context).apply { orientation = VERTICAL }
        groups += group
        group.addView(TextView(context).apply {
            text = name
            textSize = 10f
            typeface = Look.SANS
            setTextColor(Look.DIM)
            setPadding(dpi(3f), dpi(6f), 0, dpi(3f))
        })
        val line = LinearLayout(context).apply { orientation = HORIZONTAL; gravity = Gravity.CENTER }
        val chips = labels.mapIndexed { i, t ->
            TextView(context).apply {
                text = t
                textSize = 11f
                gravity = Gravity.CENTER
                isSingleLine = true
                // (six to a row: tighter)
                val side = dpi(if (labels.size > 5) 1f else 4f)
                setPadding(side, dpi(7f), side, dpi(7f))
                setOnClickListener {
                    if (now() == i) {
                        if (again == null) return@setOnClickListener
                        again(i)
                    } else {
                        pick(i)
                    }
                    show()
                    changed?.invoke(Choices(aid, zebra, grey, scope, grid, spiral, magnifier, peaking, peakLevel))
                }
            }
        }
        val margin = dpi(if (labels.size > 5) 1.5f else 2f)
        for (c in chips) line.addView(c, LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f).apply { setMargins(margin, 0, margin, 0) })
        group.addView(line)
        rows += chips to now
    }

    fun set(c: Choices) {
        val (aid, zebra, grey, scope, grid, spiral, magnifier, peaking, peakLevel) = c
        this.peaking = peaking
        this.peakLevel = peakLevel
        this.magnifier = magnifier
        this.grid = grid
        this.spiral = spiral
        this.aid = aid
        this.zebra = zebra
        this.grey = grey
        this.scope = scope
        show()
    }

    private fun show() {
        for ((chips, now) in rows) chips.forEachIndexed { i, c ->
            val on = i == now()
            c.typeface = if (on) Look.SANS_BOLD else Look.SANS
            c.setTextColor(if (on) Look.ON_TEXT else Look.TEXT)
            c.background = if (on) panelDrawable(c, 12f, Look.ON) else panelDrawable(c, 12f)
        }
    }
}

// The scope: drawn from the raw frames' latest (Native.takeScopeData, polled ten times a second
// while shown; the player's, its own), as a picture on glass with its graticule
private val LN1P by lazy { FloatArray(65536) { ln(1f + it) } }

class ScopeView(context: Context) : View(context) {
    var source: (Int, IntArray, IntArray) -> Int = { seen, data, info -> Native.takeScopeData(seen, data, info) }
    var kind = 0               // (Assist.SCOPES' index; 0: none)
        set(v) { if (field == v) return; field = v; seen = 0; picture = null; requestLayout(); invalidate(); poll() }
    var grey = -3.5f           // (stops under the clip: the grey line)
    // the RAW / LOOK switch, in its top right corner (the player's: `switchable`); `look`: asked for
    // the picture's values (its encoding and look, 0 .. 100%), not the raw's stops
    var switchable = false
        set(v) { field = v; invalidate() }
    var look = false
        set(v) { field = v; invalidate() }
    private var seen = 0
    private val data = IntArray(3 * Assist.COLS * Assist.LEVELS)
    // (what, cells, the noise floor in hundredths of a stop: 0 not known; 1 the picture's values,
    // middle grey's level then in thousandths)
    private val info = IntArray(5)
    private var floor = 0f            // (the noise floor, stops under the clip; 0: not known)
    private var developed = false     // (the data: the picture's values, 0 .. 1)
    private var greyLevel = 0f
    private val chip = RectF()
    private var picture: Bitmap? = null
    private var pixels = IntArray(0)
    private val clipped = FloatArray(3)   // (the histogram's: the share of cells clipped)
    private var hist = Array(3) { FloatArray(Assist.BINS) }
    private val glass = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x8C000000.toInt() }
    private val line = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x40FFFFFF; strokeWidth = 1f; style = Paint.Style.STROKE }
    private val greyLine = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x8C4CDB4C.toInt(); strokeWidth = 1.5f; style = Paint.Style.STROKE }
    private val ink = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
    private val text = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.DIM; typeface = Look.SANS }
    private val blit = Paint(Paint.FILTER_BITMAP_FLAG)
    private val noiseLine = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = 0x80FFFFFF.toInt(); style = Paint.Style.STROKE }
    private val curve = android.graphics.Path()
    private val edge = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeJoin = Paint.Join.ROUND }
    // (looked for at each of the screen's frames: a new one drawn as soon as it's made)
    private val tick = android.view.Choreographer.FrameCallback { poll() }

    init {
        text.textSize = dp(8.5f)
        line.strokeWidth = dp(0.75f)
        greyLine.strokeWidth = dp(1f)
        edge.strokeWidth = dp(1f)
        noiseLine.strokeWidth = dp(1f)
        noiseLine.pathEffect = android.graphics.DashPathEffect(floatArrayOf(dp(3f), dp(2f)), 0f)
    }

    // (its size: the vectorscope square, the others wide)
    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        // (every scope the histogram's size: the vectorscope's round in the middle of it)
        setMeasuredDimension(dpi(176f), dpi(104f))
    }

    override fun onAttachedToWindow() { super.onAttachedToWindow(); poll() }
    override fun onDetachedFromWindow() { android.view.Choreographer.getInstance().removeFrameCallback(tick); super.onDetachedFromWindow() }

    private fun poll() {
        android.view.Choreographer.getInstance().removeFrameCallback(tick)
        if (kind == 0 || !isAttachedToWindow) return
        val n = source(seen, data, info)
        if (n != 0) {
            seen = n
            val want = Assist.SCOPE_WHAT[kind]
            if (info[0] and want != 0) {
                floor = info[2] / 100f
                developed = info[3] != 0
                greyLevel = info[4] / 1000f
                build(want, info[1])
            }
        }
        android.view.Choreographer.getInstance().postFrameCallback(tick)
    }

    private fun build(what: Int, cells: Int) {
        when (what) {
            Assist.HISTOGRAM -> {
                // (each channel's counts, as a share of the tallest bin of the three, its root: the
                // low ones seen; a light smoothing, three bins)
                var top = 1
                for (i in 0 until 3 * Assist.BINS) top = max(top, data[i])
                for (c in 0 until 3) {
                    for (b in 0 until Assist.BINS) {
                        val at = c * Assist.BINS
                        val n = 0.25f * data[at + max(0, b - 1)] + 0.5f * data[at + b] + 0.25f * data[at + min(Assist.BINS - 1, b + 1)]
                        hist[c][b] = sqrt(n / top)
                    }
                    clipped[c] = if (cells > 0) data[3 * Assist.BINS + c].toFloat() / cells else 0f
                }
            }
            Assist.WAVEFORM, Assist.PARADE -> {
                val planes = if (what == Assist.PARADE) 3 else 1
                val bw = if (planes == 3) Assist.COLS / 2 * 3 else Assist.COLS
                makePicture(bw, Assist.LEVELS)
                pixels.fill(0)
                var top = 1
                for (i in 0 until planes * Assist.COLS * Assist.LEVELS) top = max(top, data[i])
                val norm = 1f / lnOf(top)
                val colours = if (planes == 3) intArrayOf(0xFF5050, 0x50FF50, 0x6080FF) else intArrayOf(0xE8F0E8)
                for (p in 0 until planes) for (col in 0 until Assist.COLS) {
                    // (the parade: each channel in a third, two columns a pixel)
                    val x = if (planes == 3) p * (Assist.COLS / 2) + col / 2 else col
                    for (lv in 0 until Assist.LEVELS) {
                        val n = data[(p * Assist.COLS + col) * Assist.LEVELS + lv]
                        if (n == 0) continue
                        val a = (min(1f, 0.25f + 0.75f * lnOf(n) * norm) * 255).toInt()
                        val at = (Assist.LEVELS - 1 - lv) * bw + x
                        pixels[at] = max(pixels[at] ushr 24, a) shl 24 or colours[p]
                    }
                }
                picture!!.setPixels(pixels, 0, bw, 0, 0, bw, Assist.LEVELS)
            }
            Assist.VECTOR -> {
                makePicture(Assist.VEC, Assist.VEC)
                pixels.fill(0)
                var top = 1
                for (i in 0 until Assist.VEC * Assist.VEC) top = max(top, data[i])
                val norm = 1f / lnOf(top)
                for (i in 0 until Assist.VEC * Assist.VEC) {
                    val n = data[i]
                    if (n == 0) continue
                    val a = (min(1f, 0.3f + 0.7f * lnOf(n) * norm) * 255).toInt()
                    pixels[i] = a shl 24 or 0xE8F0E8
                }
                picture!!.setPixels(pixels, 0, Assist.VEC, 0, 0, Assist.VEC, Assist.VEC)
            }
        }
        invalidate()
    }

    // ln(1 + n): by a table for the counts (the waveform's and the vectorscope's: 16 bits), a load
    // and not a log a bin
    private fun lnOf(n: Int) = if (n in 0..65535) LN1P[n] else ln(1f + n)

    private fun makePicture(w: Int, h: Int) {
        val p = picture
        if (p == null || p.width != w || p.height != h) {
            picture = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
            pixels = IntArray(w * h)
        }
    }

    override fun onDraw(c: Canvas) {
        if (kind == 0) return
        val r = dp(10f)
        val box = RectF(0f, 0f, width.toFloat(), height.toFloat())
        c.drawRoundRect(box, r, r, glass)
        val pad = dp(6f)
        val area = RectF(pad, pad, width - pad, height - pad)
        // (a level's height in the area: stops under the clip, the clip on top; the picture's values
        // (Look): 0 .. 1 evenly)
        fun yOf(stops: Float) = area.top + (-stops / Assist.STOPS) * area.height()
        fun xOf(stops: Float) = area.left + (stops + Assist.STOPS) / Assist.STOPS * area.width()
        fun yAt(v: Float) = area.bottom - v * area.height()
        fun xAt(v: Float) = area.left + v * area.width()
        // the noise floor, a dashed line: below it, the sensor's own noise (a capped lens reads there too)
        val noisy = !developed && floor < 0f && floor > -Assist.STOPS
        when (kind) {
            1 -> {
                if (noisy) {
                    c.drawLine(xOf(floor), area.top, xOf(floor), area.bottom, noiseLine)
                }
                if (developed) {   // (quarters; grey where the picture has it)
                    for (q in 0..4) c.drawLine(xAt(q / 4f), area.top, xAt(q / 4f), area.bottom, line)
                    c.drawLine(xAt(greyLevel), area.top, xAt(greyLevel), area.bottom, greyLine)
                } else {
                    for (s in 0..Assist.STOPS step 2) c.drawLine(xOf(-s.toFloat()), area.top, xOf(-s.toFloat()), area.bottom, line)
                    c.drawLine(xOf(grey), area.top, xOf(grey), area.bottom, greyLine)
                }
                val colours = intArrayOf(0x80FF4040.toInt(), 0x8040FF40.toInt(), 0x804070FF.toInt())
                val bw = area.width() / Assist.BINS
                for (ch in 0 until 3) {
                    // (a filled curve through the bins' middles, an edge on it)
                    ink.color = colours[ch]
                    curve.reset()
                    curve.moveTo(area.left, area.bottom)
                    for (b in 0 until Assist.BINS) curve.lineTo(area.left + (b + 0.5f) * bw, area.bottom - hist[ch][b] * area.height())
                    curve.lineTo(area.right, area.bottom)
                    curve.close()
                    c.drawPath(curve, ink)
                    edge.color = colours[ch] or 0xFF000000.toInt()
                    c.drawPath(curve, edge)
                    // (clipped: a bar at the right, its share said)
                    if (clipped[ch] > 0.0005f) {
                        ink.color = colours[ch] or 0xFF000000.toInt()
                        c.drawRect(area.right - dp(3f), area.top + ch * area.height() / 3, area.right, area.top + (ch + 1) * area.height() / 3, ink)
                    }
                }
                val worst = clipped.max()
                if (worst > 0.0005f) {
                    text.color = Look.REC
                    c.drawText(String.format(java.util.Locale.US, "clip %.1f%%", worst * 100), area.left + dp(2f), area.top + text.textSize, text)
                    text.color = Look.DIM
                }
            }
            2, 3 -> {
                if (noisy) {
                    c.drawLine(area.left, yOf(floor), area.right, yOf(floor), noiseLine)
                }
                if (developed) {
                    for (q in 0..4) c.drawLine(area.left, yAt(q / 4f), area.right, yAt(q / 4f), line)
                    c.drawLine(area.left, yAt(greyLevel), area.right, yAt(greyLevel), greyLine)
                } else {
                    for (s in 0..Assist.STOPS step 2) c.drawLine(area.left, yOf(-s.toFloat()), area.right, yOf(-s.toFloat()), line)
                    c.drawLine(area.left, yOf(grey), area.right, yOf(grey), greyLine)
                }
                if (kind == 3) for (k in 1..2) c.drawLine(area.left + area.width() * k / 3, area.top, area.left + area.width() * k / 3, area.bottom, line)
                picture?.let { c.drawBitmap(it, Rect(0, 0, it.width, it.height), area, blit) }
                // (the top's value: the clip, 0 stops; the picture's 100%; at the left, the switch at the right)
                val topText = if (developed) "100" else "0"
                if (switchable) c.drawText(topText, area.left + dp(1f), area.top + text.textSize, text)
                else c.drawText(topText, area.right - text.measureText(topText) - dp(1f), area.top + text.textSize, text)
            }
            4 -> {
                val cx = area.centerX()
                val cy = area.centerY()
                val rad = min(area.width(), area.height()) / 2
                picture?.let { c.drawBitmap(it, Rect(0, 0, it.width, it.height), RectF(cx - rad, cy - rad, cx + rad, cy + rad), blit) }
                c.drawCircle(cx, cy, rad, line)
                c.drawLine(cx - rad, cy, cx + rad, cy, line)
                c.drawLine(cx, cy - rad, cx, cy + rad, line)
                // the skin tone line (123°, counterclockwise from Cb's +)
                val a = Math.toRadians(123.0)
                c.drawLine(cx, cy, cx + (rad * Math.cos(a)).toFloat(), cy - (rad * Math.sin(a)).toFloat(), greyLine)
                // 75% bars' targets: R, Yl, G, Cy, B, Mg
                val bars = arrayOf(floatArrayOf(.75f, 0f, 0f), floatArrayOf(.75f, .75f, 0f), floatArrayOf(0f, .75f, 0f),
                    floatArrayOf(0f, .75f, .75f), floatArrayOf(0f, 0f, .75f), floatArrayOf(.75f, 0f, .75f))
                val names = listOf("R", "Yl", "G", "Cy", "B", "Mg")
                bars.forEachIndexed { i, (r, g, b) ->
                    val y = 0.2126f * r + 0.7152f * g + 0.0722f * b
                    val cb = (b - y) / 1.8556f
                    val cr = (r - y) / 1.5748f
                    val tx = cx + cb * 2 * rad
                    val ty = cy - cr * 2 * rad
                    c.drawRect(tx - dp(3f), ty - dp(3f), tx + dp(3f), ty + dp(3f), line)
                    c.drawText(names[i], tx + dp(4f), ty + dp(3f), text)
                }
            }
        }
        if (switchable) {
            // the switch: RAW (the data's stops) or LOOK (the picture as shown), a pill at the top right
            val t = if (look) "LOOK" else "RAW"
            val w = text.measureText(t) + dp(10f)
            chip.set(width - dp(9f) - w, dp(5f), width - dp(9f), dp(5f) + dp(14f))
            ink.color = if (look) 0xE6FFFFFF.toInt() else 0x59000000
            c.drawRoundRect(chip, dp(7f), dp(7f), ink)
            c.drawRoundRect(chip, dp(7f), dp(7f), line)
            text.color = if (look) 0xFF101214.toInt() else Look.TEXT
            c.drawText(t, chip.centerX() - text.measureText(t) / 2, chip.centerY() + text.textSize * 0.35f, text)
            text.color = Look.DIM
        }
    }

    // (a tap at x, y on the switch, its reach a little wider)
    fun onSwitch(x: Float, y: Float) = switchable && x >= chip.left - dp(10f) && x <= chip.right + dp(8f) && y <= chip.bottom + dp(10f)
}
