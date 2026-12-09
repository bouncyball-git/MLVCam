// Plays a recording (half size, its frames' own white balance and lens shading, upright: native
// Player; with its sound, in sync; paused, the frame at full size) or shows a still (Android's DNG
// decoder), in the recorder's look: the file's balloons along the top (name, MLV version, frame,
// rate, codec, sound; the zoom; loop), the timeline, timecode and transport along the bottom (to
// the start, a frame back, play / pause, a frame on, to the end; the clip before and after, the
// browser's order). Pinch to zoom, drag to look around, a double tap for fit or 1:1 (full-size
// pixels), a tap shows or hides the controls; playing, they fade after a while.
//
// SPDX-License-Identifier: GPL-2.0-or-later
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

class PlayerActivity : Activity(), TextureView.SurfaceTextureListener {
    private fun dpi(v: Float) = (v * resources.displayMetrics.density).roundToInt()
    private val ui = Handler(Looper.getMainLooper())
    private lateinit var root: FrameLayout
    private lateinit var frame: AspectFrame
    private lateinit var top: FrameLayout
    private lateinit var balloons: Balloons
    private lateinit var bottom: LinearLayout
    private lateinit var zoomBadge: TextView
    private val loop by lazy { IconButton(this, Glyph.LOOP, 34f).apply { isToggle = true } }
    private val prev by lazy { IconButton(this, Glyph.PREV, 38f) }
    private val next by lazy { IconButton(this, Glyph.NEXT, 38f) }
    private lateinit var timeline: TimelineBar
    private lateinit var playButton: PlayButton
    private lateinit var timeNow: TextView
    private lateinit var timeCount: TextView
    private lateinit var timeTotal: TextView
    private lateinit var state: TextView
    private var opened = false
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
    // the clips before and after this one (the browser's order: newest first)
    private var before: Library.Item? = null
    private var after: Library.Item? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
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
            val c = insets.displayCutout
            val side = dpi(10f)
            (top.layoutParams as ViewGroup.MarginLayoutParams).setMargins((c?.safeInsetLeft ?: 0) + side, (c?.safeInsetTop ?: 0) + side,
                (c?.safeInsetRight ?: 0) + side, 0)
            (bottom.layoutParams as ViewGroup.MarginLayoutParams).setMargins((c?.safeInsetLeft ?: 0), 0, (c?.safeInsetRight ?: 0), 0)
            bottom.setPadding(side, dpi(28f), side, (c?.safeInsetBottom ?: 0) + dpi(14f))
            if (Build.VERSION.SDK_INT >= 30 && insets.isVisible(WindowInsets.Type.systemBars())) ui.post { hideSystemBars() }
            root.requestLayout()
            insets
        }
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
                tx -= dx; ty -= dy; applyZoom(); return true
            }
        })
        view.setOnTouchListener { _, e -> scaler.onTouchEvent(e); if (!scaler.isInProgress) gestures.onTouchEvent(e); true }

        Thread {
            val ok = if (path != null) Native.playerOpen(path, null) else Native.playerOpen(name, Drive(contentResolver, tree!!).reader())
            val e = if (ok) "" else Native.lastError()
            ui.post {
                if (!ok) {
                    setBalloons(listOf(name to null, "can't play: $e" to Look.WARN))
                    return@post
                }
                opened = true
                val i = Native.playerInfo()
                val t = Native.playerText().split("\n")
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
                fullWidth = 2 * i[4].toInt()
                surface?.let { Native.playerSurface(it) }
                Native.playerSeek(0)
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
        top = FrameLayout(this)
        val close = IconButton(this, Glyph.CLOSE, 34f).apply { setOnClickListener { finish() } }
        top.addView(close, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.START or Gravity.TOP))
        balloons = Balloons(this, true)
        top.addView(balloons, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP).apply {
            setMargins(dpi(44f), dpi(2f), dpi(44f), 0)
        })
        // (the zoom: fit, 1:1 or how much; a tap: fit, or 1:1 when fitted)
        zoomBadge = balloon("fit").apply {
            setOnClickListener { if (!isStill) zoomTo(if (scale > 1.05f) 1f else oneToOne(), view.width / 2f, view.height / 2f) }
        }
        val right = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; gravity = Gravity.END }
        right.addView(zoomBadge)
        if (!isStill) right.addView(loop, LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply { topMargin = dpi(6f) })
        loop.setOnClickListener { loop.on = !loop.on; getSharedPreferences("mlvcam", MODE_PRIVATE).edit().putBoolean("playLoop", loop.on).apply(); poke() }
        loop.on = getSharedPreferences("mlvcam", MODE_PRIVATE).getBoolean("playLoop", false)
        top.addView(right, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.END or Gravity.TOP))
        root.addView(top, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP))
        setBalloons(listOf(name to null))
    }

    private fun setBalloons(items: List<Pair<String, Int?>>) {
        balloons.removeAllViews()
        for ((t, color) in items) balloons.addView(balloon(t, color))
    }

    private fun buildBottom() {
        bottom = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            // (a shade rising from the bottom: the controls read on any picture)
            background = GradientDrawable(GradientDrawable.Orientation.BOTTOM_TOP, intArrayOf(0xB3000000.toInt(), 0x66000000, 0x00000000))
            isClickable = true   // (a tap on it isn't the picture's)
        }
        fun label(gravity: Int, bold: Boolean = false, color: Int = Look.TEXT) = TextView(this).apply {
            textSize = if (bold) 13f else 11.5f
            typeface = if (bold) Look.SANS_BOLD else Look.SANS
            fontFeatureSettings = "tnum"
            setTextColor(color)
            this.gravity = gravity
            isSingleLine = true
        }
        timeNow = label(Gravity.START, bold = true)
        timeCount = label(Gravity.CENTER, color = Look.DIM)
        timeTotal = label(Gravity.END, color = Look.DIM)
        state = label(Gravity.CENTER, color = Look.DIM).apply { textSize = 10f; setPadding(0, dpi(4f), 0, 0) }
        timeline = TimelineBar(this).apply {
            timecode = { f -> timecode(f) }
            onDrag = { d ->
                // (playing, it goes on from where the drag let go)
                if (d) { wasPlaying = Status(Native.playerStatus()).playing; Native.playerPlay(false) }
                else if (wasPlaying) Native.playerPlay(true)
                poke()
            }
            onScrub = { f -> Native.playerSeek(f); showTimes(f) }
        }
        playButton = PlayButton(this).apply { setOnClickListener { playPause() } }
        val start = IconButton(this, Glyph.START, 40f).apply { setOnClickListener { Native.playerPlay(false); Native.playerSeek(0); poke() } }
        val back = IconButton(this, Glyph.BACK, 40f).apply { setOnClickListener { Native.playerStep(-1); poke() } }
        val fwd = IconButton(this, Glyph.FORWARD, 40f).apply { setOnClickListener { Native.playerStep(1); poke() } }
        val end = IconButton(this, Glyph.END, 40f).apply { setOnClickListener { Native.playerPlay(false); Native.playerSeek(frames - 1); poke() } }
        prev.setOnClickListener { before?.let { go(it) } }
        next.setOnClickListener { after?.let { go(it) } }
        prev.isEnabled = false
        next.isEnabled = false

        val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        fun gap(w: Float) = View(this).also { row.addView(it, LinearLayout.LayoutParams(dpi(w), 1)) }
        if (!isStill) {
            val times = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; setPadding(dpi(10f), 0, dpi(10f), 0) }
            times.addView(timeNow, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            times.addView(timeCount, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            times.addView(timeTotal, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            bottom.addView(times)
            bottom.addView(timeline)
            row.addView(prev); gap(10f); row.addView(start); gap(6f); row.addView(back); gap(12f)
            row.addView(playButton); gap(12f); row.addView(fwd); gap(6f); row.addView(end); gap(10f); row.addView(next)
        } else {
            row.addView(prev); gap(24f); row.addView(next)
        }
        bottom.addView(row, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply { topMargin = dpi(2f) })
        bottom.addView(state)
        root.addView(bottom, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM))
    }

    private fun playPause() {
        val s = Status(Native.playerStatus())
        if (!s.playing && s.frame >= frames - 1) Native.playerSeek(0)   // (at the end: from the start)
        Native.playerPlay(!s.playing)
        poke()
    }

    // (the clips before and after this one, as the browser lists them)
    private fun findNeighbours(name: String) {
        val path = intent.getStringExtra("path")
        Thread {
            val all = try { Library.scan(this) } catch (_: Exception) { emptyList() }
            val k = all.indexOfFirst { it.name == name && (path == null || it.files.any { f -> f.absolutePath == path }) }
            ui.post {
                if (k < 0) return@post
                before = all.getOrNull(k - 1)   // (newer)
                after = all.getOrNull(k + 1)    // (older)
                prev.isEnabled = before != null
                next.isEnabled = after != null
            }
        }.start()
    }

    private fun go(item: Library.Item) {
        startActivity(Library.playIntent(this, item))
        finish()
        @Suppress("DEPRECATION") overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out)
    }

    // --- showing and hiding the controls (playing: they fade after 3 s untouched) ---

    private var shown = true
    private val fade = Runnable { if (Status(Native.playerStatus()).playing && !timeline.dragging) showControls(false) }

    private fun poke() {
        if (!shown) showControls(true)
        ui.removeCallbacks(fade)
        ui.postDelayed(fade, 3000)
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
    private fun showStill(name: String, path: String?, doc: Uri?) {
        val image = ImageView(this)
        frame.addView(image, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        image.setOnClickListener { toggleControls() }
        zoomBadge.visibility = View.GONE
        Thread {
            val bitmap = try {
                val source = if (path != null) ImageDecoder.createSource(File(path)) else ImageDecoder.createSource(contentResolver, doc!!)
                ImageDecoder.decodeBitmap(source) { d, i, _ ->
                    val scale = maxOf(1, maxOf(i.size.width, i.size.height) / 2400)
                    d.setTargetSize(i.size.width / scale, i.size.height / scale)
                }
            } catch (e: Exception) {
                ui.post { setBalloons(listOf(name to null, "can't show: $e" to Look.WARN)) }
                return@Thread
            }
            // (the decoder leaves the DNG's Orientation to us)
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
            val upright = if (degrees == 0) bitmap else android.graphics.Bitmap.createBitmap(bitmap, 0, 0, bitmap.width, bitmap.height,
                Matrix().apply { postRotate(degrees.toFloat()) }, true)
            ui.post {
                frame.setAspect(upright.width, upright.height)
                image.setImageBitmap(upright)
                setBalloons(listOf(name to null, "DNG still" to null, "${bitmap.width}×${bitmap.height}" to null,
                    "Android's rendering" to Look.DIM))
            }
        }.start()
    }

    private class Status(v: DoubleArray) {
        val frame = v[0].toInt()
        val playing = v[1] != 0.0
        val shownFps = v[2]
        val decodeMs = v[3]
        val full = v.size > 4 && v[4] != 0.0
    }

    private fun oneToOne() = maxOf(2f, fullWidth.toFloat() / maxOf(1, view.width))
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
        val w = view.width.toFloat()
        val h = view.height.toFloat()
        tx = tx.coerceIn(w - w * scale, 0f)
        ty = ty.coerceIn(h - h * scale, 0f)
        zoom.setScale(scale, scale)
        zoom.postTranslate(tx, ty)
        view.setTransform(zoom)
        view.invalidate()   // (else the new transform shows only with the next frame)
        val one = oneToOne()
        zoomBadge.text = when {
            scale < 1.02f -> "fit"
            kotlin.math.abs(scale - one) < 0.02f -> "1:1"
            else -> String.format(Locale.US, "%.1f×", scale)
        }
    }

    private val tick = object : Runnable {
        override fun run() {
            val s = Status(Native.playerStatus())
            // (loop: at the end, from the start again)
            if (loop.on && frames > 1 && s.frame >= frames - 1 && (s.playing || playedLast)) {
                Native.playerSeek(0)
                Native.playerPlay(true)
            }
            playedLast = s.playing
            if (!timeline.dragging) {
                timeline.frame = s.frame
                showTimes(s.frame)
            }
            playButton.playing = s.playing
            state.text = when {
                s.playing -> String.format(Locale.US, "playing · %.1f fps · %.0f ms a frame", s.shownFps, s.decodeMs)
                s.full -> "paused · full size"
                else -> "paused"
            }
            if (s.playing && shown && !ui.hasCallbacks(fade)) ui.postDelayed(fade, 3000)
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
        if (opened) Native.playerSurface(s)
    }
    override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, width: Int, height: Int) { applyZoom() }
    override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
        if (opened) Native.playerSurface(null)
        surface?.release()
        surface = null
        return true
    }
    override fun onSurfaceTextureUpdated(st: SurfaceTexture) {}

    override fun onPause() {
        if (opened) Native.playerPlay(false)
        super.onPause()
    }

    override fun onDestroy() {
        ui.removeCallbacks(tick)
        ui.removeCallbacks(fade)
        if (opened) Native.playerClose()
        super.onDestroy()
    }
}
