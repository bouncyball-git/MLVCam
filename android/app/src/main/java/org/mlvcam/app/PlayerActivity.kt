// Plays a recording (half size, its frames' own white balance and lens shading, upright: native
// Player) or shows a still (Android's DNG decoder): play / pause, a frame back or on, seek.
//
// SPDX-License-Identifier: GPL-2.0-or-later
package org.mlvcam.app

import android.app.Activity
import android.graphics.ImageDecoder
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.SurfaceHolder
import android.view.SurfaceView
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

class PlayerActivity : Activity(), SurfaceHolder.Callback {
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

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val path = intent.getStringExtra("path") ?: return finish()
        val file = File(path)
        val root = FrameLayout(this)
        root.setBackgroundColor(0xFF000000.toInt())
        frame = AspectFrame(this)
        root.addView(frame, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT, Gravity.CENTER))
        info = TextView(this).apply {
            setBackgroundColor(0x80000000.toInt()); setTextColor(0xFFFFFFFF.toInt()); textSize = 12f
            typeface = android.graphics.Typeface.MONOSPACE; setPadding(16, 12, 16, 12); text = file.name
        }
        root.addView(info, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.TOP))
        setContentView(root)
        root.setOnApplyWindowInsetsListener { _, insets ->
            if (Build.VERSION.SDK_INT >= 30) {
                val b = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                (info.layoutParams as ViewGroup.MarginLayoutParams).topMargin = b.top
                if (::controls.isInitialized) (controls.layoutParams as ViewGroup.MarginLayoutParams).bottomMargin = b.bottom
                root.requestLayout()
            }
            insets
        }

        if (file.extension.equals("DNG", true)) return showStill(file)

        // a recording: its surface, the controls; opened on a thread (a long one is scanned)
        val surface = SurfaceView(this)
        frame.addView(surface, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        controls = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setBackgroundColor(0x80000000.toInt()); setPadding(16, 8, 16, 8) }
        seek = SeekBar(this)
        seek.setOnSeekBarChangeListener(object : SeekBar.OnSeekBarChangeListener {
            override fun onProgressChanged(s: SeekBar, p: Int, fromUser: Boolean) { if (fromUser) Native.playerSeek(p) }
            override fun onStartTrackingTouch(s: SeekBar) { seeking = true; Native.playerPlay(false) }
            override fun onStopTrackingTouch(s: SeekBar) { seeking = false }
        })
        controls.addView(seek)
        time = TextView(this).apply { setTextColor(0xFFFFFFFF.toInt()); typeface = android.graphics.Typeface.MONOSPACE; textSize = 12f; gravity = Gravity.CENTER }
        controls.addView(time)
        val row = LinearLayout(this).apply { gravity = Gravity.CENTER }
        fun button(label: String, f: () -> Unit) = Button(this).apply { text = label; minWidth = 0; setOnClickListener { f() } }
        row.addView(button("−1") { Native.playerStep(-1) })
        playButton = button("▶") { Native.playerPlay(Status(Native.playerStatus()).playing.not()) }
        row.addView(playButton)
        row.addView(button("+1") { Native.playerStep(1) })
        controls.addView(row)
        root.addView(controls, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM))
        frame.setOnClickListener { controls.visibility = if (controls.visibility == View.VISIBLE) View.GONE else View.VISIBLE }

        Thread {
            val ok = Native.playerOpen(path)
            val e = if (ok) "" else Native.lastError()
            ui.post {
                if (!ok) {
                    info.text = "${file.name}\ncan't play: $e"
                    return@post
                }
                opened = true
                val i = Native.playerInfo()
                val (codec, camera) = Native.playerText().split("\n").let { it[0] to it.getOrElse(1) { "" } }
                frames = i[3].toInt()
                fps = i[6]
                seek.max = (frames - 1).coerceAtLeast(0)
                info.text = String.format(Locale.US, "%s\n%dx%d %s, %d frames at %.3f fps%s\n%s", file.name, i[0].toInt(), i[1].toInt(),
                    codec, frames, fps, if (i[7] > 0) ", sound" else "", camera)
                frame.setAspect(i[4].toInt(), i[5].toInt())
                surface.holder.setFixedSize(i[4].toInt(), i[5].toInt())
                surface.holder.addCallback(this)
                if (surface.holder.surface?.isValid == true) Native.playerSurface(surface.holder.surface)
                Native.playerSeek(0)
                ui.post(tick)
            }
        }.start()
    }

    // A still: Android's DNG decoder, scaled to the screen
    private fun showStill(file: File) {
        val image = ImageView(this)
        frame.addView(image, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        Thread {
            val bitmap = try {
                ImageDecoder.decodeBitmap(ImageDecoder.createSource(file)) { d, i, _ ->
                    val scale = maxOf(1, maxOf(i.size.width, i.size.height) / 2400)
                    d.setTargetSize(i.size.width / scale, i.size.height / scale)
                }
            } catch (e: Exception) {
                ui.post { info.text = "${file.name}\ncan't show: $e" }
                return@Thread
            }
            // (the decoder leaves the DNG's Orientation to us)
            val degrees = try {
                when (android.media.ExifInterface(file.path).getAttributeInt(android.media.ExifInterface.TAG_ORIENTATION, 1)) {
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
                info.text = "${file.name}\n${bitmap.width}x${bitmap.height} (Android's DNG rendering)"
            }
        }.start()
    }

    private class Status(v: DoubleArray) {
        val frame = v[0].toInt()
        val playing = v[1] != 0.0
        val shownFps = v[2]
        val decodeMs = v[3]
    }

    private val tick = object : Runnable {
        override fun run() {
            val s = Status(Native.playerStatus())
            if (!seeking) seek.progress = s.frame
            playButton.text = if (s.playing) "❚❚" else "▶"
            fun t(f: Int) = (f / fps).let { String.format(Locale.US, "%d:%05.2f", (it / 60).toInt(), it % 60) }
            time.text = String.format(Locale.US, "%s / %s  %d/%d  %s  %.0f ms", t(s.frame), t(frames - 1), s.frame + 1, frames,
                if (s.playing) String.format(Locale.US, "%.1f fps", s.shownFps) else "paused", s.decodeMs)
            ui.postDelayed(this, 100)
        }
    }

    override fun surfaceCreated(holder: SurfaceHolder) { if (opened) Native.playerSurface(holder.surface) }
    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}
    override fun surfaceDestroyed(holder: SurfaceHolder) { if (opened) Native.playerSurface(null) }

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
