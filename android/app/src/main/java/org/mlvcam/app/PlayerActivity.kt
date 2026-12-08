// Plays a recording (half size, its frames' own white balance and lens shading, upright: native
// Player; with its sound, in sync; paused, the frame at full size) or shows a still (Android's DNG
// decoder): play / pause, a frame back or on, seek; pinch to zoom, drag to look around, a double
// tap for fit or 1:1 (full-size pixels), a tap for the controls.
//
// SPDX-License-Identifier: GPL-2.0-or-later
package org.mlvcam.app

import android.app.Activity
import android.graphics.ImageDecoder
import android.graphics.Matrix
import android.graphics.SurfaceTexture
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
import android.widget.Button
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.SeekBar
import android.widget.TextView
import java.io.File
import java.util.Locale
import kotlin.math.roundToInt

class PlayerActivity : Activity(), TextureView.SurfaceTextureListener {
    private fun dpi(v: Float) = (v * resources.displayMetrics.density).roundToInt()
    private val ui = Handler(Looper.getMainLooper())
    private lateinit var frame: AspectFrame
    private lateinit var info: TextView
    private lateinit var time: TextView
    private lateinit var seek: SeekBar
    private lateinit var playButton: Button
    private lateinit var controls: LinearLayout
    private var opened = false
    private var frames = 0
    private var fps = 30.0
    private var seeking = false
    private lateinit var view: TextureView
    private var surface: Surface? = null
    private var fullWidth = 0    // the picture at full size (paused): for 1:1
    // zoom: the content scaled by `scale` (1: fits) and moved by (tx, ty), always covering the view
    private val zoom = Matrix()
    private var scale = 1f
    private var tx = 0f
    private var ty = 0f

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // a file by path, or a drive's document (opened through the drive's tree)
        val path = intent.getStringExtra("path")
        val tree = intent.getStringExtra("tree")?.let { Uri.parse(it) }
        val doc = intent.getStringExtra("doc")?.let { Uri.parse(it) }
        val name = path?.let { File(it).name } ?: intent.getStringExtra("name") ?: return finish()
        if (path == null && (tree == null || doc == null)) return finish()
        val root = FrameLayout(this)
        root.setBackgroundColor(0xFF000000.toInt())
        frame = AspectFrame(this)
        root.addView(frame, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT, Gravity.CENTER))
        info = TextView(this).apply {
            setTextColor(Look.TEXT); textSize = 11f; typeface = Look.MONO
            setPadding(dpi(12f), dpi(8f), dpi(12f), dpi(8f)); text = name
            background = panelDrawable(this, 14f)
        }
        root.addView(info, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP).apply {
            setMargins(info.dpi(12f), info.dpi(12f), info.dpi(12f), 0)
        })
        setContentView(root)
        root.setOnApplyWindowInsetsListener { _, insets ->
            if (Build.VERSION.SDK_INT >= 30) {
                val b = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                (info.layoutParams as ViewGroup.MarginLayoutParams).topMargin = b.top + info.dpi(12f)
                if (::controls.isInitialized) (controls.layoutParams as ViewGroup.MarginLayoutParams).bottomMargin = b.bottom + info.dpi(12f)
                root.requestLayout()
            }
            insets
        }

        if (name.uppercase(Locale.US).endsWith(".DNG")) return showStill(name, path, doc)

        // a recording: its view (any buffer size scaled to it, zoomed), the controls; opened on a
        // thread (a long one is scanned)
        view = TextureView(this)
        view.surfaceTextureListener = this
        frame.addView(view, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        controls = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dpi(10f), dpi(8f), dpi(10f), dpi(10f))
            background = panelDrawable(this, 18f)
        }
        seek = SeekBar(this).apply {
            progressTintList = android.content.res.ColorStateList.valueOf(Look.TEXT)
            thumbTintList = android.content.res.ColorStateList.valueOf(Look.TEXT)
            progressBackgroundTintList = android.content.res.ColorStateList.valueOf(Look.DIM)
        }
        seek.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(s: SeekBar, p: Int, fromUser: Boolean) { if (fromUser) Native.playerSeek(p) }
            override fun onStartTrackingTouch(s: SeekBar) { seeking = true; Native.playerPlay(false) }
            override fun onStopTrackingTouch(s: SeekBar) { seeking = false }
        })
        controls.addView(seek)
        time = TextView(this).apply { setTextColor(Look.TEXT); typeface = Look.MONO; textSize = 11f; gravity = Gravity.CENTER; setPadding(0, 0, 0, dpi(6f)) }
        controls.addView(time)
        val row = LinearLayout(this).apply { gravity = Gravity.CENTER }
        // transport: round frosted buttons, play the large one
        fun button(label: String, size: Float, f: () -> Unit) = Button(this).apply {
            text = label; minWidth = 0; minHeight = 0; minimumWidth = 0; minimumHeight = 0
            setTextColor(Look.TEXT); textSize = if (size > 50f) 20f else 14f; typeface = Look.SANS; isAllCaps = false
            background = panelDrawable(this, size / 2); stateListAnimator = null
            setOnClickListener { f() }
            layoutParams = LinearLayout.LayoutParams(dpi(size), dpi(size)).apply { setMargins(dpi(10f), 0, dpi(10f), 0) }
        }
        row.addView(button("−1", 46f) { Native.playerStep(-1) })
        playButton = button("▶", 60f) { Native.playerPlay(Status(Native.playerStatus()).playing.not()) }
        row.addView(playButton)
        row.addView(button("+1", 46f) { Native.playerStep(1) })
        controls.addView(row)
        root.addView(controls, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM).apply {
            setMargins(dpi(12f), 0, dpi(12f), dpi(12f))
        })
        val scaler = ScaleGestureDetector(this, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScale(d: ScaleGestureDetector): Boolean { zoomTo(scale * d.scaleFactor, d.focusX, d.focusY); return true }
        })
        val gestures = GestureDetector(this, object : GestureDetector.SimpleOnGestureListener() {
            override fun onDown(e: MotionEvent) = true
            override fun onSingleTapConfirmed(e: MotionEvent): Boolean {
                controls.visibility = if (controls.visibility == View.VISIBLE) View.GONE else View.VISIBLE
                return true
            }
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
                    info.text = "$name\ncan't play: $e"
                    return@post
                }
                opened = true
                val i = Native.playerInfo()
                val (codec, camera) = Native.playerText().split("\n").let { it[0] to it.getOrElse(1) { "" } }
                frames = i[3].toInt()
                fps = i[6]
                seek.max = (frames - 1).coerceAtLeast(0)
                info.text = String.format(Locale.US, "%s\n%dx%d %s, %d frames at %.3f fps%s\n%s", name, i[0].toInt(), i[1].toInt(),
                    codec, frames, fps, if (i[7] > 0) ", sound" else "", camera)
                frame.setAspect(i[4].toInt(), i[5].toInt())
                fullWidth = 2 * i[4].toInt()
                surface?.let { Native.playerSurface(it) }
                Native.playerSeek(0)
                ui.post(tick)
            }
        }.start()
    }

    // A still: Android's DNG decoder, scaled to the screen (a file, or a drive's document)
    private fun showStill(name: String, path: String?, doc: Uri?) {
        val image = ImageView(this)
        frame.addView(image, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        Thread {
            val bitmap = try {
                val source = if (path != null) ImageDecoder.createSource(File(path)) else ImageDecoder.createSource(contentResolver, doc!!)
                ImageDecoder.decodeBitmap(source) { d, i, _ ->
                    val scale = maxOf(1, maxOf(i.size.width, i.size.height) / 2400)
                    d.setTargetSize(i.size.width / scale, i.size.height / scale)
                }
            } catch (e: Exception) {
                ui.post { info.text = "$name\ncan't show: $e" }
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
                android.graphics.Matrix().apply { postRotate(degrees.toFloat()) }, true)
            ui.post {
                frame.setAspect(upright.width, upright.height)
                image.setImageBitmap(upright)
                info.text = "$name\n${bitmap.width}x${bitmap.height} (Android's DNG rendering)"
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
    }

    private val tick = object : Runnable {
        override fun run() {
            val s = Status(Native.playerStatus())
            if (!seeking) seek.progress = s.frame
            playButton.text = if (s.playing) "❚❚" else "▶"
            fun t(f: Int) = (f / fps).let { String.format(Locale.US, "%d:%05.2f", (it / 60).toInt(), it % 60) }
            time.text = String.format(Locale.US, "%s / %s  %d/%d  %s", t(s.frame), t(frames - 1), s.frame + 1, frames,
                if (s.playing) String.format(Locale.US, "%.1f fps  %.0f ms", s.shownFps, s.decodeMs) else if (s.full) "paused · full size" else "paused")
            ui.postDelayed(this, 100)
        }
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
        if (opened) Native.playerClose()
        super.onDestroy()
    }
}
