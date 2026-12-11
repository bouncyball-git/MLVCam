// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// Plays a recording (half size, its frames' own white balance and lens shading, upright: native
// Player; with its sound, in sync; paused, the frame at full size) or shows a still (MLVCam's own
// developed as a paused frame; any other by Android's DNG decoder), in the recorder's look: the
// file's balloons along the top (name, MLV version, frame, rate, codec, sound; the state: playing
// or paused, the zoom), along the bottom as wide as the screen: the timecode and the timeline,
// then in one line (two where it's narrow: the sound and ✕ below) the transport, compact, from the
// left (the clip before, to the start, a frame back, play / pause, a frame on, to the end, the clip
// after, the browser's order, among what it showed: All, Videos or Stills), loop, the scope
// (histogram, waveform, parade or vectorscope of the frame shown, from its raw values, at the top
// left or where it's dragged to, a tap on it the next), ⓘ (the file's information as a modal), the sound (mute; KAAPlay's
// meters, L above and R below, the fader in dB between them) and ✕, all centred. Fitted, a swipe left or right goes
// to the clip after or before. Pinch to zoom, drag to look around, a double tap for fit or 1:1
// (full-size pixels), a tap shows or hides the controls; playing, they fade after a while.
package org.mlvcam.app

import android.app.Activity
import android.graphics.ImageDecoder
import android.graphics.Matrix
import android.graphics.SurfaceTexture
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.GestureDetector
import android.view.Gravity
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.Surface
import android.view.TextureView
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import java.io.File
import java.util.Locale
import kotlin.math.roundToInt

// (the screens, as Native.playerOpen numbers them)
private const val SCREEN_SRGB = 1
private const val SCREEN_P3 = 2
private const val SCREEN_HLG = 3

class PlayerActivity : Activity(), TextureView.SurfaceTextureListener {
    private fun dpi(v: Float) = (v * resources.displayMetrics.density).roundToInt()
    private val ui = Handler(Looper.getMainLooper())
    private lateinit var root: FrameLayout
    private lateinit var frame: AspectFrame
    private lateinit var top: FrameLayout
    private lateinit var balloons: Balloons
    private lateinit var bottom: LinearLayout
    private lateinit var stateBalloon: TextView   // (the last of the top's: playing or paused, the zoom)
    // (a recording's buttons compact: one line in landscape; a still's as they were)
    private val small get() = if (isStill) 30f else 28f
    private val loop by lazy { IconButton(this, Glyph.LOOP, small).apply { isToggle = true } }
    // the look: its panel (lit while any of it isn't 0)
    private val lookButton by lazy { IconButton(this, Glyph.LOOK, small).apply { isToggle = true; contentDescription = "look" } }

    // --- the look over the data: global (every clip's and still's), kept; the sliders' values:
    // exposure in tenths of a stop, contrast, vibrance, saturation -128 .. 128; all 0 the data's own ---

    // (the clips' look and the stills' apart)
    private val lookKeys by lazy {
        val keys = arrayOf("lookExposure", "lookContrast", "lookVibrance", "lookSaturation")
        if (isStill) Array(4) { "still" + keys[it].replaceFirstChar { c -> c.uppercase() } } else keys
    }
    private val look by lazy { IntArray(4) { prefs.getInt(lookKeys[it], 0) } }
    private var lookPanel: LookPanel? = null
    private var lookBack: Any? = null   // (the OnBackInvokedCallback while it's open, API 33+)
    // (middle grey where the camera put it: Assist's setting, as the scopes)
    private val greyStops by lazy { Assist.GREY_AT[prefs.getInt("grey", 1).coerceIn(0, Assist.GREY_AT.size - 1)] }

    // (the native look: exposure in stops; contrast a power, each 100 twice or half (128: 2.4 or
    // 0.41); saturation and vibrance +1 each 100 up (128: +1.28), down to none (-1) at -128)
    private fun lookArgs(): FloatArray {
        fun more(v: Int) = if (v >= 0) v / 100f else v / 128f
        return floatArrayOf(look[0] / 10f, Math.pow(2.0, look[1] / 100.0).toFloat(), 1 + more(look[3]), more(look[2]))
    }

    private fun applyLook(id: Int) {
        val a = lookArgs()
        Native.playerLook(id, a[0], a[1], a[2], a[3])
    }

    private fun lookChanged(v: IntArray) {
        v.copyInto(look)
        prefs.edit().apply { for (i in 0 until 4) putInt(lookKeys[i], look[i]) }.apply()
        lookButton.on = look.any { it != 0 }
        if (opened) applyLook(playerId)
        renderStill()
        makeStillScope()
    }

    private fun openLook() {
        if (lookPanel != null) return
        val panel = LookPanel(this, look).apply {
            onChange = { lookChanged(it) }
            onClose = { closeLook() }
            onDrag = { dx, dy -> lookTx += dx; lookTy += dy; placeLook() }
        }
        lookPanel = panel
        lookButton.on = true
        // (it floats where it was left (kept); at first at the bottom right, over the controls)
        lookTx = prefs.getFloat("lookX", Float.NaN)
        lookTy = prefs.getFloat("lookY", Float.NaN)
        root.addView(panel, FrameLayout.LayoutParams(minOf(dpi(320f), root.width - 2 * (sideInset + dpi(10f))),
            ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.START))
        panel.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> placeLook() }
        panel.alpha = 0f
        panel.animate().alpha(1f).setDuration(150).start()
        ui.removeCallbacks(fade)   // (the controls stay while it's open)
        if (Build.VERSION.SDK_INT >= 33) {
            val cb = android.window.OnBackInvokedCallback { closeLook() }
            onBackInvokedDispatcher.registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_OVERLAY, cb)
            lookBack = cb
        }
    }

    private fun closeLook() {
        val panel = lookPanel ?: return
        lookPanel = null
        if (!lookTx.isNaN()) prefs.edit().putFloat("lookX", lookTx).putFloat("lookY", lookTy).apply()
        if (Build.VERSION.SDK_INT >= 33) (lookBack as? android.window.OnBackInvokedCallback)?.let { onBackInvokedDispatcher.unregisterOnBackInvokedCallback(it) }
        lookBack = null
        lookButton.on = look.any { it != 0 }
        panel.animate().alpha(0f).setDuration(120).withEndAction { root.removeView(panel) }.start()
        poke()
    }

    // The look's card where it was dragged to (NaN: not yet: the bottom right, over the controls),
    // within the margins
    private var lookTx = Float.NaN
    private var lookTy = Float.NaN
    private fun placeLook() {
        val v = lookPanel ?: return
        if (root.width == 0 || v.width == 0) return
        val side = sideInset + dpi(10f)
        val minX = side.toFloat()
        val maxX = maxOf(minX, (root.width - side - v.width).toFloat())
        val minY = (topInset + dpi(10f)).toFloat()
        val maxY = maxOf(minY, (root.height - bottomInset - dpi(10f) - v.height).toFloat())
        if (lookTx.isNaN() || lookTy.isNaN()) { lookTx = maxX; lookTy = (root.height - bottom.height - dpi(8f) - v.height).toFloat() }
        lookTx = lookTx.coerceIn(minX, maxX)
        lookTy = lookTy.coerceIn(minY, maxY)
        v.translationX = lookTx
        v.translationY = lookTy
    }

    // our still's scopes (as a clip's, of its raw data), made again as the scope or the look changes;
    // the scope view takes the latest
    private var stillScopeSeq = 0
    private val stillScopeData by lazy { IntArray(3 * Assist.COLS * Assist.LEVELS) }
    private val stillScopeInfo = IntArray(5)
    private var stillScopeBusy = false
    private var stillScopeAgain = false

    private fun makeStillScope() {
        val id = stillId
        if (id == 0 || scopeKind == 0 || !::scopeView.isInitialized) return
        if (stillScopeBusy) { stillScopeAgain = true; return }
        stillScopeBusy = true
        val what = Assist.SCOPE_WHAT[scopeKind]
        val look = scopeView.look
        val a = lookArgs()
        Thread {
            val d = IntArray(stillScopeData.size)
            val info = IntArray(5)
            val ok = Native.stillScopes(id, what, stillScreen, greyStops, look, a[0], a[1], a[2], a[3], d, info)
            ui.post {
                stillScopeBusy = false
                if (ok) { d.copyInto(stillScopeData); info.copyInto(stillScopeInfo); ++stillScopeSeq }
                if (stillScopeAgain) { stillScopeAgain = false; makeStillScope() }
            }
        }.start()
    }

    // Our stills for the screen as the clips are (the same development, the same screen: HDR where
    // it can, else wide colour, else sRGB), where a bitmap can hold it: 10 bits from Android 13, HLG's
    // colours from 14
    private val stillScreen by lazy {
        when {
            screen == SCREEN_HLG && Build.VERSION.SDK_INT >= 34 -> SCREEN_HLG
            screen != SCREEN_SRGB && Build.VERSION.SDK_INT >= 33 -> SCREEN_P3
            else -> SCREEN_SRGB
        }
    }

    // (its bitmap: HLG's or P3's colours in 10 bits, else sRGB's in 8; null: no memory for it)
    private fun stillBitmapFor(w: Int, h: Int): android.graphics.Bitmap? = runCatching {
        if (stillScreen != SCREEN_SRGB && Build.VERSION.SDK_INT >= 33) {
            val space = android.graphics.ColorSpace.get(
                if (stillScreen == SCREEN_HLG && Build.VERSION.SDK_INT >= 34) android.graphics.ColorSpace.Named.BT2020_HLG
                else android.graphics.ColorSpace.Named.DISPLAY_P3)
            android.graphics.Bitmap.createBitmap(w, h, android.graphics.Bitmap.Config.RGBA_1010102, false, space)
        } else {
            android.graphics.Bitmap.createBitmap(w, h, android.graphics.Bitmap.Config.ARGB_8888)
        }
    }.getOrNull()

    // our still, kept to be made again as the look changes
    private var stillId = 0
    private var stillBitmap: android.graphics.Bitmap? = null
    private var stillImage: ImageView? = null
    private var stillBusy = false
    private var stillAgain = false

    private fun renderStill() {
        val id = stillId
        val b = stillBitmap ?: return
        if (stillBusy) { stillAgain = true; return }   // (the latest after this one)
        stillBusy = true
        val a = lookArgs()
        Thread {
            Native.stillRender(id, b, stillScreen, greyStops, a[0], a[1], a[2], a[3])
            ui.post {
                stillBusy = false
                stillImage?.invalidate()
                if (stillAgain) { stillAgain = false; renderStill() }
            }
        }.start()
    }
    private val info by lazy { IconButton(this, Glyph.INFO, small).apply { setOnClickListener { openInfo() } } }
    // (✕: the last of the transport, after ⓘ)
    private val close by lazy { IconButton(this, Glyph.CLOSE, small).apply { setOnClickListener { finish() }; contentDescription = "close" } }
    private var self: Library.Item? = null   // (this file as the browser lists it: its size, date, place)
    private val prev by lazy { IconButton(this, Glyph.PREV, small) }
    private val next by lazy { IconButton(this, Glyph.NEXT, small) }
    private lateinit var timeline: TimelineBar
    private lateinit var playButton: PlayButton
    private lateinit var timeNow: TextView
    private lateinit var timeCount: TextView
    private lateinit var timeTotal: TextView
    // (the controls below the timeline: the transport and tools, then the sound and ✕; one line
    // when wide, else two)
    private lateinit var controls: LinearLayout
    private lateinit var soundLine: LinearLayout
    private var wide: Boolean? = null
    private val prefs by lazy { getSharedPreferences("mlvcam", MODE_PRIVATE) }
    // the scope (Assist.SCOPES' index; 0: none), at the top left, and its button
    private lateinit var scopeView: ScopeView
    companion object {
        // (the scope dragged: from its place at the top left; kept while the app runs, from clip to clip)
        private var scopeTx = 0f
        private var scopeTy = 0f
    }
    private val scopeButton by lazy { IconButton(this, Glyph.SCOPE, small).apply { isToggle = true; contentDescription = "scope" } }
    private var scopeKind = 0
    // the sound: mute; its meters, L and R, the volume between them (kept: the camera's prefs)
    private val mute by lazy { MuteButton(this).apply { background = panelDrawable(this, 14f) } }
    private val sound by lazy { SoundStrip(this) }
    private var opened = false
    private var playerId = 0   // (the native player's, ours: closed by it)
    private var frames = 0
    private var fps = 30.0
    private var wasPlaying = false
    private lateinit var view: TextureView
    private var surface: Surface? = null
    private var fullWidth = 0    // the picture at full size (paused): for 1:1
    private var isStill = false
    // zoom: the content scaled by `scale` (1: fits) and moved by (tx, ty), always covering the view
    private val zoom = Matrix()
    private var scale = 1f
    private var tx = 0f
    private var ty = 0f
    // the clips before and after this one (the browser's order: newest first; of its All, Videos or Stills)
    private var before: Library.Item? = null
    private var neighboursKnown = false
    private var after: Library.Item? = null

    // The screen (Native.playerOpen's display): HDR if it shows HLG (Android 14 on: an app's HDR
    // drawn into its window), wide colour if it has it, else sRGB
    private var screen = SCREEN_SRGB
    private fun screenKind(): Int {
        @Suppress("DEPRECATION")
        val d = (if (Build.VERSION.SDK_INT >= 30) display else null) ?: windowManager.defaultDisplay ?: return SCREEN_SRGB
        @Suppress("DEPRECATION")
        val hlg = d.isHdr && d.hdrCapabilities?.supportedHdrTypes?.contains(android.view.Display.HdrCapabilities.HDR_TYPE_HLG) == true
        return when {
            hlg && Build.VERSION.SDK_INT >= 34 -> SCREEN_HLG
            d.isWideColorGamut -> SCREEN_P3
            else -> SCREEN_SRGB
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        holdTurn(android.content.pm.ActivityInfo.SCREEN_ORIENTATION_FULL_SENSOR)   // (the camera's rotation lock held)
        // the pictures for this phone's screen, all the frames hold as well as it shows them: HDR
        // (HLG) where it can, else wide colour (P3), else sRGB; the window told, so Android maps
        // them to the screen as it is (its gamut, its brightness, its HDR headroom)
        screen = screenKind()
        window.colorMode = when (screen) {
            SCREEN_HLG -> android.content.pm.ActivityInfo.COLOR_MODE_HDR
            SCREEN_P3 -> android.content.pm.ActivityInfo.COLOR_MODE_WIDE_COLOR_GAMUT
            else -> android.content.pm.ActivityInfo.COLOR_MODE_DEFAULT
        }
        // a file by path, or a drive's document (opened through the drive's tree)
        val path = intent.getStringExtra("path")
        val tree = intent.getStringExtra("tree")?.let { Uri.parse(it) }
        val doc = intent.getStringExtra("doc")?.let { Uri.parse(it) }
        val name = path?.let { File(it).name } ?: intent.getStringExtra("name") ?: return finish()
        if (path == null && (tree == null || doc == null)) return finish()
        isStill = name.uppercase(Locale.US).endsWith(".DNG")
        hideSystemBars()
        root = FrameLayout(this)
        root.setBackgroundColor(0xFF000000.toInt())
        frame = AspectFrame(this)
        root.addView(frame, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT, Gravity.CENTER))
        buildTop(name)
        buildBottom()
        setContentView(root)
        // (the whole screen: the controls clear of the camera's hole and the screen's rounded edges)
        root.setOnApplyWindowInsetsListener { _, insets ->
            // (the hole's side's inset on both sides: centred on the screen, not beside the hole)
            val c = insets.displayCutout
            sideInset = maxOf(c?.safeInsetLeft ?: 0, c?.safeInsetRight ?: 0)
            val side = sideInset + dpi(10f)
            (top.layoutParams as ViewGroup.MarginLayoutParams).setMargins(side, (c?.safeInsetTop ?: 0) + dpi(10f), side, 0)
            bottomInset = c?.safeInsetBottom ?: 0
            topInset = c?.safeInsetTop ?: 0
            padBottom()
            if (Build.VERSION.SDK_INT >= 30 && insets.isVisible(WindowInsets.Type.systemBars())) ui.post { hideSystemBars() }
            root.requestLayout()
            insets
        }
        root.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> padBottom() }
        root.clipChildren = false
        findNeighbours(name)

        if (isStill) return showStill(name, path, doc)

        // a recording: its view (any buffer size scaled to it, zoomed), the controls; opened on a
        // thread (a long one is scanned)
        view = TextureView(this)
        view.surfaceTextureListener = this
        frame.addView(view, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        val scaler = ScaleGestureDetector(this, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScale(d: ScaleGestureDetector): Boolean { zoomTo(scale * d.scaleFactor, d.focusX, d.focusY); return true }
        })
        val gestures = GestureDetector(this, object : GestureDetector.SimpleOnGestureListener() {
            override fun onDown(e: MotionEvent) = true
            override fun onSingleTapConfirmed(e: MotionEvent): Boolean { toggleControls(); return true }
            override fun onDoubleTap(e: MotionEvent): Boolean {   // fit, or 1:1 with the full size's pixels
                zoomTo(if (scale > 1.05f) 1f else oneToOne(), e.x, e.y)
                return true
            }
            override fun onScroll(e1: MotionEvent?, e2: MotionEvent, dx: Float, dy: Float): Boolean {
                if (swipeScroll(e1, e2)) return true   // (fitted: to the clip before or after)
                tx -= dx; ty -= dy; applyZoom(); return true
            }
            override fun onFling(e1: MotionEvent?, e2: MotionEvent, vx: Float, vy: Float) = swipeFling(vx, vy)
        })
        view.setOnTouchListener { _, e ->
            scaler.onTouchEvent(e)
            if (!scaler.isInProgress) gestures.onTouchEvent(e)
            swipeTouch(e)
            true
        }

        Thread {
            val id = if (path != null) Native.playerOpen(path, null, screen, greyStops)
                else Native.playerOpen(name, Drive(contentResolver, tree!!).reader(), screen, greyStops)
            if (id != 0) applyLook(id)   // (at once: its first pictures with it)
            val ok = id != 0
            val e = if (ok) "" else Native.lastError()
            ui.post {
                // (left meanwhile: no one to play it to)
                if (isDestroyed) {
                    if (ok) Native.playerClose(id)
                    return@post
                }
                if (!ok) {
                    setBalloons(listOf(name to null, "can't play: $e" to Look.WARN))
                    return@post
                }
                opened = true
                playerId = id
                val i = Native.playerInfo(playerId)
                val t = Native.playerText(playerId).split("\n")
                val codec = t.getOrElse(0) { "" }
                val version = t.getOrElse(2) { "" }.removePrefix("v")
                frames = i[3].toInt()
                fps = i[6]
                timeline.frames = frames
                timeline.fps = fps
                timeTotal.text = timecode((frames - 1).coerceAtLeast(0))
                setBalloons(listOf(name to null, (if (version.isNotEmpty()) "MLV $version" else "MLV") to null,
                    "${i[0].toInt()}×${i[1].toInt()}" to null, fpsText(fps) to null, codec to null,
                    (if (i[7] > 0) "sound" else "no sound") to (if (i[7] > 0) null else Look.DIM)))
                frame.setAspect(i[4].toInt(), i[5].toInt())
                setSound(i[7] > 0)
                setScope(scopeKind)
                fullWidth = 2 * i[4].toInt()
                surface?.let { Native.playerSurface(playerId, it) }
                Native.playerSeek(playerId, 0)
                ui.post(tick)
            }
        }.start()
    }

    // --- the controls ---

    private fun balloon(text: String, color: Int? = null) = TextView(this).apply {
        this.text = text
        textSize = 11f
        typeface = Look.SANS
        fontFeatureSettings = "tnum"
        letterSpacing = 0.03f
        gravity = Gravity.CENTER
        isSingleLine = true
        includeFontPadding = false
        setTextColor(color ?: Look.TEXT)
        setPadding(dpi(9f), 0, dpi(9f), 0)
        minHeight = dpi(30f)
        minimumHeight = dpi(30f)
        background = panelDrawable(this, 15f)
    }

    private fun buildTop(name: String) {
        // (the file's balloons, centred, and last the state's)
        top = FrameLayout(this)
        balloons = Balloons(this, true)
        top.addView(balloons, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP).apply {
            topMargin = dpi(2f)
        })
        // (as wide as its longest: the row doesn't move as it changes)
        stateBalloon = balloon("paused").apply {
            minWidth = listOf("playing 60.0 fps · 8.8×", "paused · full size · 8.8×", "paused · full size · 1:1")
                .maxOf { paint.measureText(it) }.toInt() + paddingLeft + paddingRight + 1
            minimumWidth = minWidth
        }
        loop.setOnClickListener { loop.on = !loop.on; prefs.edit().putBoolean("playLoop", loop.on).apply(); poke() }
        loop.on = prefs.getBoolean("playLoop", false)
        lookButton.on = look.any { it != 0 }
        lookButton.setOnClickListener { if (lookPanel != null) closeLook() else openLook() }
        root.addView(top, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP))
        setBalloons(listOf(name to null))
    }

    private fun setBalloons(items: List<Pair<String, Int?>>) {
        balloons.removeAllViews()
        for ((t, color) in items) balloons.addView(balloon(t, color))
        if (!isStill && opened) balloons.addView(stateBalloon)
    }

    private fun buildBottom() {
        bottom = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            // (a shade rising from the bottom: the controls read on any picture)
            background = GradientDrawable(GradientDrawable.Orientation.BOTTOM_TOP, intArrayOf(0xB3000000.toInt(), 0x66000000, 0x00000000))
            isClickable = true   // (a tap on it isn't the picture's)
            clipChildren = false   // (the timeline's bubble over the times, past its padding and top)
            clipToPadding = false
            gravity = Gravity.CENTER_HORIZONTAL
        }
        fun label(gravity: Int, bold: Boolean = false, color: Int = Look.TEXT) = TextView(this).apply {
            textSize = if (bold) 12f else 10.5f
            typeface = if (bold) Look.SANS_BOLD else Look.SANS
            fontFeatureSettings = "tnum"
            setTextColor(color)
            this.gravity = gravity
            isSingleLine = true
        }
        timeNow = label(Gravity.START, bold = true)
        timeCount = label(Gravity.CENTER, color = Look.DIM)
        timeTotal = label(Gravity.END, color = Look.DIM)
        timeline = TimelineBar(this).apply {
            timecode = { f -> this@PlayerActivity.timecode(f) }   // (the activity's: its own would be itself)
            onDrag = { d ->
                // (playing, it goes on from where the drag let go)
                if (d) { wasPlaying = Status(Native.playerStatus(playerId)).playing; Native.playerPlay(playerId, false) }
                else if (wasPlaying) Native.playerPlay(playerId, true)
                poke()
            }
            onScrub = { f -> Native.playerSeek(playerId, f); showTimes(f) }
        }
        playButton = PlayButton(this, 44f).apply { setOnClickListener { playPause() } }
        val start = IconButton(this, Glyph.START, small).apply { setOnClickListener { Native.playerPlay(playerId, false); Native.playerSeek(playerId, 0); poke() } }
        val back = IconButton(this, Glyph.BACK, small).apply { setOnClickListener { Native.playerStep(playerId, -1); poke() } }
        val fwd = IconButton(this, Glyph.FORWARD, small).apply { setOnClickListener { Native.playerStep(playerId, 1); poke() } }
        val end = IconButton(this, Glyph.END, small).apply { setOnClickListener { Native.playerPlay(playerId, false); Native.playerSeek(playerId, frames - 1); poke() } }
        prev.setOnClickListener { before?.let { go(it) } }
        next.setOnClickListener { after?.let { go(it) } }
        prev.isEnabled = false
        next.isEnabled = false

        if (!isStill) {
            val times = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; setPadding(dpi(10f), 0, dpi(10f), 0) }
            times.addView(timeNow, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            times.addView(timeCount, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            times.addView(timeTotal, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            bottom.addView(times)
            bottom.addView(timeline)
            // the transport, compact; loop, the scope, ⓘ (the gaps: arrange's)
            val first = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
            fun add(line: LinearLayout, v: View, kind: Int) {
                if (line.childCount > 0) View(this).also { gaps.add(it to kind); line.addView(it, LinearLayout.LayoutParams(1, 1)) }
                line.addView(v)
            }
            for (v in listOf(prev, start, back, playButton, fwd, end, next)) add(first, v, 0)
            add(first, loop, 1); add(first, scopeButton, 2); add(first, lookButton, 2); add(first, info, 2)
            // the sound (mute; L, the volume, R), 150 dp; ✕
            soundLine = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
            soundLine.addView(mute, LinearLayout.LayoutParams(dpi(28f), dpi(28f)))
            add(soundLine, sound, 2)
            sound.layoutParams = LinearLayout.LayoutParams(dpi(150f), ViewGroup.LayoutParams.WRAP_CONTENT)
            add(soundLine, close, 1)
            controls = LinearLayout(this).apply { gravity = Gravity.CENTER; setPadding(dpi(4f), 0, dpi(4f), 0) }
            controls.addView(first)
            controls.addView(soundLine)
            arrange(false, 360f)
            bottom.addView(controls, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
            setupTools()
        } else {
            val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER }
            fun gap(w: Float) = View(this).also { row.addView(it, LinearLayout.LayoutParams(dpi(w), 1)) }
            row.addView(prev); gap(24f); row.addView(next); gap(24f); row.addView(scopeButton); gap(6f); row.addView(lookButton); gap(6f)
            row.addView(info); gap(6f); row.addView(close)
            bottom.addView(row, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))
            setupScope()
            setScope(scopeKind)
        }
        root.addView(bottom, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM))
    }

    // The controls, centred, in one line (wide: the sound between ⓘ and ✕) or two (the transport
    // and tools; under them the sound and ✕); the gaps (the transport's, between the groups, the
    // tools') roomier in one line, tighter in two: the first line fits a phone's width
    // (the gaps, as wide as asked where there's room, else all in proportion as narrow as fits:
    // `room` the controls' width, in dp)
    private val gaps = mutableListOf<Pair<View, Int>>()
    private var gapScale = -1f
    private fun arrange(oneLine: Boolean, room: Float) {
        val sizes = if (oneLine) floatArrayOf(14f, 36f, 16f) else floatArrayOf(6f, 16f, 9f)
        val (t, g, k) = Triple(sizes[0], sizes[1], sizes[2])
        // (the buttons and the strip; the gaps: six in the transport, the groups' three, the tools' four)
        val fixed = 11 * small + 44f + 28f + 150f
        val (need, spaces) = if (oneLine) fixed to 6 * t + 3 * g + 4 * k
            else (10 * small + 44f) to 6 * t + g + 3 * k   // (the first line, the wider)
        val scale = ((room - need) / spaces).coerceIn(0f, 1f)
        if (wide == oneLine && kotlin.math.abs(scale - gapScale) < 0.01f) return
        wide = oneLine
        gapScale = scale
        controls.orientation = if (oneLine) LinearLayout.HORIZONTAL else LinearLayout.VERTICAL
        controls.getChildAt(0).layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT)
        soundLine.layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            if (oneLine) marginStart = dpi(g * scale) else topMargin = dpi(8f)
        }
        for ((v, kind) in gaps) v.layoutParams = LinearLayout.LayoutParams(dpi(sizes[kind] * scale), 1)
    }

    // A recording's tools: the scope (its view at the top left) and the sound
    private fun setupTools() {
        setupScope()
        sound.source = { if (opened) Native.playerPeaks(playerId) else doubleArrayOf(0.0, -100.0, -100.0) }
        setVolume(prefs.getFloat("playVolumeDb", 0f), prefs.getBoolean("playMute", false))
        sound.onChange = { db -> setVolume(db, false); poke() }
        // (unmuted at the fader's left end, off: to 0 dB)
        mute.setOnClickListener { setVolume(if (sound.off) 0f else sound.db, !sound.muted); poke() }
    }

    // The scope, its button and its floating view (a clip's from the player, a still's made here)
    private fun setupScope() {
        scopeButton.setOnClickListener { setScope((scopeKind + 1) % Assist.SCOPES.size); poke() }
        scopeView = ScopeView(this).apply {
            source = { seen, data, info ->
                when {
                    isStill -> if (stillScopeSeq != 0 && stillScopeSeq != seen) {
                        stillScopeData.copyInto(data, 0, 0, minOf(data.size, stillScopeData.size))
                        stillScopeInfo.copyInto(info, 0, 0, minOf(info.size, stillScopeInfo.size))
                        stillScopeSeq
                    } else 0
                    opened -> Native.playerTakeScopes(playerId, seen, data, info)
                    else -> 0
                }
            }
            visibility = View.GONE
            setOnClickListener { setScope(scopeKind % (Assist.SCOPES.size - 1) + 1) }   // (a tap on it: the next)
        }
        root.addView(scopeView, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.START))
        // (it floats: dragged anywhere within the margins, the point under the finger staying under
        // it; a tap, the next scope)
        val slop = android.view.ViewConfiguration.get(this).scaledTouchSlop
        var downX = 0f
        var downY = 0f
        var dragging = false
        scopeView.setOnTouchListener { v, e ->
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> { downX = e.x; downY = e.y; dragging = false }
                MotionEvent.ACTION_MOVE -> {
                    if (!dragging && kotlin.math.hypot(e.x - downX, e.y - downY) > slop) dragging = true
                    if (dragging) {
                        scopeTx += e.x - downX
                        scopeTy += e.y - downY
                        placeScope()
                    }
                }
                MotionEvent.ACTION_UP -> if (!dragging) {
                    // (the switch: RAW or LOOK, kept; elsewhere, the next scope)
                    if (scopeView.onSwitch(e.x, e.y)) {
                        prefs.edit().putBoolean("playScopeLook", !scopeView.look).apply()
                        setScope(scopeKind)
                    } else {
                        v.performClick()
                    }
                }
            }
            true
        }
        // (its size changes with the scope: kept within the margins)
        scopeView.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> placeScope() }
        scopeKind = prefs.getInt("playScope", 0).coerceIn(0, Assist.SCOPES.size - 1)
    }

    // The volume (dB on the meters' scale, 0.5 dB steps; at the fader's left end, off) and mute: to
    // the player, kept; the speaker struck while muted or off, one wave under -12 dB
    private fun setVolume(db: Float, muted: Boolean) {
        sound.db = db
        sound.muted = muted
        mute.isActivated = muted || sound.off
        mute.low = sound.db < -12f
        sendVolume()
        prefs.edit().putFloat("playVolumeDb", sound.db).putBoolean("playMute", muted).apply()
    }

    private fun sendVolume() {
        if (opened) Native.playerVolume(playerId, if (sound.off) 0f else Math.pow(10.0, sound.db / 20.0).toFloat(), sound.muted)
    }

    // The sound's controls: dimmed and off with none
    private fun setSound(on: Boolean) {
        for (v in listOf(mute, sound)) {
            v.isEnabled = on
            v.alpha = if (on) 1f else 0.35f
        }
        sendVolume()
    }

    // The scope shown (Assist.SCOPES' index; 0: none), kept; the player makes it of its frames
    private fun setScope(kind: Int) {
        scopeKind = kind
        prefs.edit().putInt("playScope", kind).apply()
        scopeButton.on = kind != 0
        val grey = Assist.GREY_AT[prefs.getInt("grey", 1).coerceIn(0, Assist.GREY_AT.size - 1)]
        scopeView.grey = grey
        scopeView.switchable = true
        scopeView.look = prefs.getBoolean("playScopeLook", false)
        scopeView.kind = kind
        scopeView.visibility = if (kind == 0) View.GONE else View.VISIBLE
        if (opened) Native.playerScopes(playerId, Assist.SCOPE_WHAT[kind], grey, scopeView.look)
        if (isStill) makeStillScope()
    }

    // the bottom's controls as wide as the screen, in one line where there's room (else two), as
    // low as the screen allows; the scope under the top's balloons, at the left
    private var bottomInset = 0
    private var sideInset = 0
    private var topInset = 0
    private fun padBottom() {
        val side = sideInset + dpi(10f)
        val b = bottomInset + dpi(4f)
        if (bottom.paddingLeft != side || bottom.paddingBottom != b) bottom.post { bottom.setPadding(side, dpi(16f), side, b) }
        if (::controls.isInitialized && bottom.width > 0) {
            val one = bottom.width - 2 * side >= dpi(560f)
            val room = (bottom.width - 2 * side - controls.paddingLeft - controls.paddingRight) / resources.displayMetrics.density - 2f
            controls.post { arrange(one, room) }
        }
        if (::scopeView.isInitialized) {
            val lp = scopeView.layoutParams as FrameLayout.LayoutParams
            val y = top.bottom + dpi(8f)
            if (lp.topMargin != y || lp.leftMargin != side) scopeView.post {
                lp.topMargin = y
                lp.leftMargin = side
                scopeView.layoutParams = lp
            }
            placeScope()
        }
    }

    // The scope where it was dragged to, within the margins (the screen's, the camera hole's)
    private fun placeScope() {
        val v = scopeView
        if (root.width == 0 || v.width == 0) return
        val lp = v.layoutParams as FrameLayout.LayoutParams
        val side = sideInset + dpi(10f)
        val minX = (side - lp.leftMargin).toFloat()
        val maxX = maxOf(minX, (root.width - side - v.width - lp.leftMargin).toFloat())
        val minY = (topInset + dpi(10f) - lp.topMargin).toFloat()
        val maxY = maxOf(minY, (root.height - bottomInset - dpi(10f) - v.height - lp.topMargin).toFloat())
        scopeTx = scopeTx.coerceIn(minX, maxX)
        scopeTy = scopeTy.coerceIn(minY, maxY)
        v.translationX = scopeTx
        v.translationY = scopeTy
    }

    private fun playPause() {
        val s = Status(Native.playerStatus(playerId))
        if (!s.playing && s.frame >= frames - 1) Native.playerSeek(playerId, 0)   // (at the end: from the start)
        Native.playerPlay(playerId, !s.playing)
        poke()
    }

    // (the clips before and after this one, as the browser lists them)
    private fun findNeighbours(name: String) {
        val path = intent.getStringExtra("path")
        Thread {
            // (as the browser showed them: All, Videos or Stills)
            val all = (try { Library.scan(this) } catch (_: Exception) { emptyList() }).filter {
                when (intent.getIntExtra("filter", 0)) { 1 -> it.isMlv; 2 -> !it.isMlv; else -> true }
            }
            val k = all.indexOfFirst { it.name == name && (path == null || it.files.any { f -> f.absolutePath == path }) }
            ui.post {
                if (k < 0) return@post
                neighboursKnown = true
                self = all[k]
                before = all.getOrNull(k - 1)   // (newer)
                after = all.getOrNull(k + 1)    // (older)
                prev.isEnabled = before != null
                next.isEnabled = after != null
            }
        }.start()
    }

    private fun go(item: Library.Item) {
        // (this one's player closed first: its threads and memory freed before the next opens)
        ui.removeCallbacks(tick)
        ui.removeCallbacks(fade)
        if (opened) {
            opened = false
            Native.playerClose(playerId)
        }
        startActivity(Library.playIntent(this, item, intent.getIntExtra("filter", 0)))
        finish()
        @Suppress("DEPRECATION") overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out)
    }

    // --- a swipe to the clip before or after (fitted, not zoomed): the picture follows the finger
    // (held back where there's none that way); let go past 15 % of the screen (at most 120 dp), or flicked, it
    // goes on out and the clip that way opens; else it springs back. Left: the next (older), as ›. ---

    private var swiping = false
    private var flung = 0   // (-1 to the left, 1 to the right)
    private var downX = 0f
    private var downY = 0f

    // (after the detectors: where it went down; at the end, the decision from where it let go, not
    // from the drags the detector reported: a quick swipe may bring few)
    private fun swipeTouch(e: MotionEvent) {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> { downX = e.rawX; downY = e.rawY; flung = 0 }
            MotionEvent.ACTION_UP -> endSwipe(e.rawX - downX, e.rawY - downY)
            MotionEvent.ACTION_CANCEL -> endSwipe(0f, 0f)
        }
    }

    private fun swipeScroll(e1: MotionEvent?, e2: MotionEvent): Boolean {
        if (e1 == null || scale > 1.02f || e2.pointerCount > 1) return false
        val dx = e2.rawX - e1.rawX   // (raw: the view moves with it)
        val dy = e2.rawY - e1.rawY
        if (!swiping && kotlin.math.abs(dx) > dpi(12f) && kotlin.math.abs(dx) > kotlin.math.abs(dy) * 1.5f) swiping = true
        if (swiping) frame.translationX = dx * (if ((if (dx < 0) after else before) == null) 0.25f else 1f)
        return swiping
    }

    private fun swipeFling(vx: Float, vy: Float): Boolean {
        if (scale > 1.02f || kotlin.math.abs(vx) < dpi(250f) || kotlin.math.abs(vx) < kotlin.math.abs(vy)) return false
        flung = if (vx < 0) -1 else 1
        return true
    }

    private fun endSwipe(totalX: Float, totalY: Float) {
        // (a fling counts only the way the finger went: a quick touch's speed can come out the other way)
        val f = if (flung != 0 && (flung < 0) == (totalX < 0)) flung else 0
        flung = 0
        // (a quick one: flung, far enough and sideways, though no drag was reported)
        val quick = f != 0 && scale <= 1.02f && kotlin.math.abs(totalX) > dpi(32f) && kotlin.math.abs(totalX) > kotlin.math.abs(totalY) * 1.5f
        if (!swiping && !quick) return
        swiping = false
        val dx = if (frame.translationX != 0f) frame.translationX else totalX
        // (far enough: 15 % of the width, at most 120 dp; a light swipe does)
        val enough = minOf(root.width * 0.15f, dpi(120f).toFloat())
        val way = if (f != 0) f else if (kotlin.math.abs(dx) > enough) (if (dx < 0) -1 else 1) else 0
        val target = when {
            way < 0 && dx <= 0 -> after
            way > 0 && dx >= 0 -> before
            else -> null
        }
        frame.animate().cancel()
        android.util.Log.i("MLVCam", "swipe: ${totalX.toInt()} px, flung $f, way $way: ${target?.name ?: "back"}" +
            if (way != 0 && target == null) " (none that way${if (!neighboursKnown) ": not known yet" else ""})" else "")
        if (target != null) {
            // (on from where the finger left it: the time by the way still to go)
            val left = kotlin.math.abs(way * root.width - frame.translationX) / root.width.coerceAtLeast(1)
            frame.animate().translationX(way * root.width.toFloat()).setDuration((60 + 160 * left).toLong())
                .setInterpolator(android.view.animation.DecelerateInterpolator()).withEndAction { go(target) }.start()
        }
        else frame.animate().translationX(0f).setDuration(180).start()
    }

    // --- the file's information, as a modal (ⓘ): the file's place, size and date, then what its
    // headers and metadata say (Native.fileInfo) ---

    private var infoPanel: InfoPanel? = null
    private var infoBack: Any? = null   // (the OnBackInvokedCallback while it's open, API 33+)

    private fun openInfo() {
        if (infoPanel != null) return
        val name = intent.getStringExtra("path")?.let { File(it).name } ?: intent.getStringExtra("name") ?: return
        val panel = InfoPanel(this).apply { setTitle(name); setText("#File\nReading\t…"); onClose = { closeInfo() } }
        infoPanel = panel
        root.addView(panel, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        panel.alpha = 0f
        panel.animate().alpha(1f).setDuration(150).start()
        if (Build.VERSION.SDK_INT >= 33) {
            val cb = android.window.OnBackInvokedCallback { closeInfo() }
            onBackInvokedDispatcher.registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, cb)
            infoBack = cb
        }
        val path = intent.getStringExtra("path")
        val tree = intent.getStringExtra("tree")?.let { Uri.parse(it) }
        val item = self
        Thread {
            val native = Native.fileInfo(path ?: name, if (path == null && tree != null) Drive(contentResolver, tree).reader() else null)
            val file = StringBuilder("#File\n")
            file.append("Name\t$name\n")
            if (item != null) {
                val parts = if (item.files.size > 1) " in ${item.files.size} files" else ""
                file.append(String.format(Locale.US, "Size\t%.1f MB%s\n", item.bytes / 1e6, parts))
                file.append("Modified\t" + java.text.SimpleDateFormat("yyyy-MM-dd HH:mm:ss", Locale.US).format(java.util.Date(item.modified)) + "\n")
                file.append("Where\t${item.where}\n")
            }
            if (path != null) file.append("Folder\t${File(path).parent}\n")
            ui.post { if (infoPanel === panel) panel.setText(file.toString() + native) }
        }.start()
    }

    private fun closeInfo() {
        val panel = infoPanel ?: return
        infoPanel = null
        if (Build.VERSION.SDK_INT >= 33) (infoBack as? android.window.OnBackInvokedCallback)?.let { onBackInvokedDispatcher.unregisterOnBackInvokedCallback(it) }
        infoBack = null
        panel.animate().alpha(0f).setDuration(120).withEndAction { root.removeView(panel) }.start()
    }

    @Deprecated("Back: the info first")
    override fun onBackPressed() {
        if (lookPanel != null) closeLook() else if (infoPanel != null) closeInfo() else @Suppress("DEPRECATION") super.onBackPressed()
    }

    // --- showing and hiding the controls (playing: they fade after HIDE_MS untouched) ---

    private val HIDE_MS = 5000L

    private var shown = true
    private val fade = Runnable { if (Status(Native.playerStatus(playerId)).playing && !timeline.dragging && lookPanel == null) showControls(false) }

    private fun poke() {
        if (!shown) showControls(true)
        ui.removeCallbacks(fade)
        ui.postDelayed(fade, HIDE_MS)
    }

    private fun toggleControls() {
        showControls(!shown)
        if (shown) poke()
    }

    private fun showControls(on: Boolean) {
        shown = on
        for (v in listOf(top, bottom)) {
            v.animate().cancel()
            if (on) { v.visibility = View.VISIBLE; v.animate().alpha(1f).setDuration(160).start() }
            else v.animate().alpha(0f).setDuration(260).withEndAction { if (!shown) v.visibility = View.INVISIBLE }.start()
        }
    }

    // --- time ---

    // "HH:MM:SS:FF", the frames by the rate rounded (a film's timecode)
    private fun timecode(f: Int): String {
        val base = fps.roundToInt().coerceAtLeast(1)
        val s = f / base
        return String.format(Locale.US, "%02d:%02d:%02d:%02d", s / 3600, s / 60 % 60, s % 60, f % base)
    }

    private fun fpsText(f: Double) = if (kotlin.math.abs(f - f.roundToInt()) < 0.01) "${f.roundToInt()} fps" else String.format(Locale.US, "%.3f fps", f)

    private fun showTimes(f: Int) {
        timeNow.text = timecode(f)
        timeCount.text = String.format(Locale.US, "%d / %d", f + 1, frames)
    }

    // A still: Android's DNG decoder, scaled to the screen (a file, or a drive's document)
    // A still: MLVCam's own developed as the player's frames (its colour, shading and white balance,
    // full size: a fraction of Android's time), any other by Android's DNG decoder, scaled to the
    // screen (a file, or a drive's document)
    private fun showStill(name: String, path: String?, doc: Uri?) {
        // (zoomed as a clip: pinch, drag to look around, a double tap for fit or 1:1; its matrix the
        // picture fitted, then the zoom)
        val image = ImageView(this).apply { scaleType = ImageView.ScaleType.MATRIX }
        stillView = image
        frame.addView(image, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        image.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> applyZoom() }
        val scaler = ScaleGestureDetector(this, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScale(d: ScaleGestureDetector): Boolean { zoomTo(scale * d.scaleFactor, d.focusX, d.focusY); return true }
        })
        val gestures = GestureDetector(this, object : GestureDetector.SimpleOnGestureListener() {
            override fun onDown(e: MotionEvent) = true
            override fun onSingleTapConfirmed(e: MotionEvent): Boolean { toggleControls(); return true }
            override fun onDoubleTap(e: MotionEvent): Boolean {
                zoomTo(if (scale > 1.05f) 1f else oneToOne(), e.x, e.y)
                return true
            }
            override fun onScroll(e1: MotionEvent?, e2: MotionEvent, dx: Float, dy: Float): Boolean {
                if (swipeScroll(e1, e2)) return true   // (fitted: to the file before or after)
                tx -= dx; ty -= dy; applyZoom(); return true
            }
            override fun onFling(e1: MotionEvent?, e2: MotionEvent, vx: Float, vy: Float) = swipeFling(vx, vy)
        })
        image.setOnTouchListener { _, e ->
            scaler.onTouchEvent(e)
            if (!scaler.isInProgress) gestures.onTouchEvent(e)
            swipeTouch(e)
            true
        }
        val tree = intent.getStringExtra("tree")?.let { Uri.parse(it) }
        val a = lookArgs()
        Thread {
            val t0 = System.nanoTime()
            val size = Native.stillOpen(path ?: name, if (path == null && tree != null) Drive(contentResolver, tree).reader() else null)
            val ours = size?.let { s ->
                // (no memory for it: Android's decoder, smaller)
                val b = stillBitmapFor(s[0], s[1])
                if (b != null && Native.stillRender(s[2], b, stillScreen, greyStops, a[0], a[1], a[2], a[3])) b
                else { Native.stillClose(s[2]); null }
            }
            if (ours == null) android.util.Log.i("MLVCam", "still $name: Android's decoder (${Native.lastError()})")
            val upright = ours ?: androidStill(name, path, doc) ?: return@Thread
            android.util.Log.i("MLVCam", String.format(Locale.US, "still %s: %dx%d in %.0f ms (%s)", name, upright.width, upright.height,
                (System.nanoTime() - t0) / 1e6, if (ours != null) "ours" else "Android's"))
            ui.post {
                if (ours != null && !isDestroyed) {   // (kept: the look made again on it)
                    stillId = size!![2]; stillBitmap = ours; stillImage = image
                    if (look.any { it != 0 } && !a.contentEquals(lookArgs())) renderStill()
                    makeStillScope()
                } else if (ours != null) Native.stillClose(size!![2])
                if (ours == null) { lookButton.isEnabled = false; scopeButton.isEnabled = false }   // (Android's rendering: no look, no raw)
                frame.setAspect(upright.width, upright.height)
                fullWidth = upright.width   // (1:1: its pixels)
                image.setImageBitmap(upright)
                applyZoom()
                setBalloons(listOf(name to null, "DNG still" to null, "${upright.width}×${upright.height}" to null) +
                    (if (ours == null) listOf("Android's rendering" to Look.DIM) else emptyList()))
            }
        }.start()
    }

    // Android's DNG decoder (a DNG not of ours), turned upright (the decoder leaves Orientation to us)
    private fun androidStill(name: String, path: String?, doc: Uri?): android.graphics.Bitmap? {
        val bitmap = try {
            val source = if (path != null) ImageDecoder.createSource(File(path)) else ImageDecoder.createSource(contentResolver, doc!!)
            ImageDecoder.decodeBitmap(source) { d, i, _ ->
                val scale = maxOf(1, maxOf(i.size.width, i.size.height) / 2400)
                d.setTargetSize(i.size.width / scale, i.size.height / scale)
            }
        } catch (e: Exception) {
            ui.post { setBalloons(listOf(name to null, "can't show: $e" to Look.WARN)) }
            return null
        }
        val degrees = try {
            val exif = if (path != null) android.media.ExifInterface(path)
                       else contentResolver.openInputStream(doc!!)!!.use { android.media.ExifInterface(it) }
            when (exif.getAttributeInt(android.media.ExifInterface.TAG_ORIENTATION, 1)) {
                android.media.ExifInterface.ORIENTATION_ROTATE_90 -> 90
                android.media.ExifInterface.ORIENTATION_ROTATE_180 -> 180
                android.media.ExifInterface.ORIENTATION_ROTATE_270 -> 270
                else -> 0
            }
        } catch (e: Exception) { 0 }
        return if (degrees == 0) bitmap else android.graphics.Bitmap.createBitmap(bitmap, 0, 0, bitmap.width, bitmap.height,
            Matrix().apply { postRotate(degrees.toFloat()) }, true)
    }

    private class Status(v: DoubleArray) {
        val frame = v[0].toInt()
        val playing = v[1] != 0.0
        val shownFps = v[2]
        val decodeMs = v[3]
        val full = v.size > 4 && v[4] != 0.0
    }

    // (the view zoomed: the clip's, or the still's image)
    private var stillView: ImageView? = null
    private fun zoomed(): View? = if (isStill) stillView else if (::view.isInitialized) view else null

    private fun oneToOne() = maxOf(2f, fullWidth.toFloat() / maxOf(1, zoomed()?.width ?: 1))
    private fun maxScale() = maxOf(4f, 4 * oneToOne())

    // to `s` (clamped), the point (fx, fy) of the view staying where it is
    private fun zoomTo(s: Float, fx: Float, fy: Float) {
        val n = s.coerceIn(1f, maxScale())
        tx = fx - (fx - tx) * n / scale
        ty = fy - (fy - ty) * n / scale
        scale = n
        applyZoom()
    }

    private fun applyZoom() {
        val v = zoomed() ?: return
        val w = v.width.toFloat()
        val h = v.height.toFloat()
        tx = tx.coerceIn(w - w * scale, 0f)
        ty = ty.coerceIn(h - h * scale, 0f)
        if (v is ImageView) {
            // (the still: its picture fitted to the view, then zoomed)
            val d = v.drawable ?: return
            if (w <= 0f || d.intrinsicWidth <= 0 || d.intrinsicHeight <= 0) return
            zoom.setScale(w / d.intrinsicWidth, h / d.intrinsicHeight)
            zoom.postScale(scale, scale)
            zoom.postTranslate(tx, ty)
            v.imageMatrix = zoom
            v.invalidate()
            return
        }
        zoom.setScale(scale, scale)
        zoom.postTranslate(tx, ty)
        view.setTransform(zoom)
        view.invalidate()   // (else the new transform shows only with the next frame)
    }

    // the zoom as said in the state's balloon ("" fitted)
    private fun zoomText(): String = when {
        scale < 1.02f -> ""
        kotlin.math.abs(scale - oneToOne()) < 0.02f -> " · 1:1"
        else -> String.format(Locale.US, " · %.1f×", scale)
    }

    private val tick = object : Runnable {
        override fun run() {
            val s = Status(Native.playerStatus(playerId))
            // (loop: at the end, from the start again)
            if (loop.on && frames > 1 && s.frame >= frames - 1 && (s.playing || playedLast)) {
                Native.playerSeek(playerId, 0)
                Native.playerPlay(playerId, true)
            }
            playedLast = s.playing
            if (!timeline.dragging) {
                timeline.frame = s.frame
                showTimes(s.frame)
            }
            playButton.playing = s.playing
            val state = (if (s.playing) String.format(Locale.US, "playing %.1f fps", s.shownFps) else if (s.full) "paused · full size" else "paused") + zoomText()
            if (stateBalloon.text.toString() != state) stateBalloon.text = state
            if (s.playing && shown && !ui.hasCallbacks(fade)) ui.postDelayed(fade, HIDE_MS)
            if (!s.playing && !shown) showControls(true)
            ui.postDelayed(this, 50)
        }
    }
    private var playedLast = false

    private fun hideSystemBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            @Suppress("DEPRECATION") window.setDecorFitsSystemWindows(false)
            window.insetsController?.let {
                it.hide(WindowInsets.Type.systemBars())
                it.systemBarsBehavior = android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        }
        window.attributes = window.attributes.apply {
            if (Build.VERSION.SDK_INT >= 30) layoutInDisplayCutoutMode = android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    override fun onSurfaceTextureAvailable(st: SurfaceTexture, width: Int, height: Int) {
        val s = Surface(st)
        surface = s
        if (opened) Native.playerSurface(playerId, s)
    }
    override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, width: Int, height: Int) { applyZoom() }
    override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
        if (opened) Native.playerSurface(playerId, null)
        surface?.release()
        surface = null
        return true
    }
    override fun onSurfaceTextureUpdated(st: SurfaceTexture) {}

    override fun onPause() {
        if (opened) Native.playerPlay(playerId, false)
        super.onPause()
    }

    override fun onDestroy() {
        ui.removeCallbacks(tick)
        ui.removeCallbacks(fade)
        if (opened) Native.playerClose(playerId)
        if (stillId != 0) Native.stillClose(stillId)
        if (lookPanel != null && !lookTx.isNaN()) prefs.edit().putFloat("lookX", lookTx).putFloat("lookY", lookTy).apply()
        super.onDestroy()
    }
}
