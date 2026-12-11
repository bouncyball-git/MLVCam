// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The preview, drawn by us: the camera's preview stream into a texture of ours (a SurfaceTexture),
// drawn with OpenGL ES on a thread of its own into this view's surface, which fills the screen and
// never changes size. The picture's shape is ours to set, so a new lens, size or rate changes it
// without a layout or a surface's callbacks: the last frame stays on screen (frozen) from the
// switch's start until the new session's first frame, and the new shape comes with that frame (the
// frames' sensor timestamps tell the old session's from the new one's). Zebras and false colour
// drawn over it here, from the raw frames' overlay (core/scope: what is recorded, not this
// processed stream): a texture of the raw frame's cells, sampled where the stream's picture is
// (both the sensor's way; the stream a centred part of the raw frame, as CropOverlay's cover()).
// Focus peaking over it all, from the stream itself: its luminance's edges (a Sobel filter), the
// strong ones marked in a colour. Colour managed: on a wide-colour screen the surface is Display
// P3's (the stream, sRGB's, brought to it; the marks too), and the magnifier develops the raw
// window as the player develops a frame for that screen (middle grey placed, the highlights
// rolled into white), wide colours and all.
package org.mlvcam.app

import android.content.Context
import android.graphics.RectF
import android.graphics.SurfaceTexture
import android.opengl.EGL14
import android.opengl.EGLConfig
import android.opengl.EGLContext
import android.opengl.EGLDisplay
import android.opengl.EGLExt
import android.opengl.EGLSurface
import android.opengl.GLES11Ext
import android.opengl.GLES20
import android.os.Handler
import android.os.HandlerThread
import android.os.Looper
import android.os.SystemClock
import android.util.AttributeSet
import android.util.Log
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.FloatBuffer

class PreviewView(context: Context, attrs: AttributeSet? = null) : SurfaceView(context, attrs), SurfaceHolder.Callback {
    // the camera's surface, once the texture is made (on the UI thread: `onReady`)
    var cameraSurface: Surface? = null
        private set
    var onReady: (() -> Unit)? = null
    // a new session's first frame shown, its shape (the stream's width and height, the sensor's
    // way): on the UI thread
    var onShape: ((Int, Int) -> Unit)? = null

    private val thread = HandlerThread("preview").apply { start() }
    private val gl = Handler(thread.looper)
    private val ui = Handler(Looper.getMainLooper())

    // (the GL thread's)
    private var display: EGLDisplay = EGL14.EGL_NO_DISPLAY
    private var eglContext: EGLContext = EGL14.EGL_NO_CONTEXT
    private var config: EGLConfig? = null
    private var pbuffer: EGLSurface = EGL14.EGL_NO_SURFACE
    private var window: EGLSurface = EGL14.EGL_NO_SURFACE
    private var windowW = 0
    private var windowH = 0
    private var texture: SurfaceTexture? = null
    private var tex = 0
    private var program = 0
    private val matrix = FloatArray(16)
    private var shownW = 0          // the shape drawn (the stream's size; 0: none yet)
    private var shownH = 0
    private var switching = false   // the old frames not drawn: the last one stays
    private var switchStart = 0L
    private var nextW = 0           // the new session's shape, its first frame after `boundaryNs`
    private var nextH = 0
    private var boundaryNs = -1L
    private var frames = 0L
    private val viewport = RectF(0f, 0f, 1f, 1f)   // the part of the picture fitted (CropOverlay's)
    private val placed = RectF()
    private val vertices: FloatBuffer = ByteBuffer.allocateDirect(16 * 4).order(ByteOrder.nativeOrder()).asFloatBuffer()
    // the aid (0 none, 1 zebras, 2 false colour), zebras' start (of the white level), middle grey
    // (stops under the clip); the raw frame's size; the overlay's texture, its latest
    private var aid = 0
    private var peakRgb: FloatArray? = null   // (focus peaking's colour; null: off)
    private var peakAt = 0.34f                // (the edge's strength it marks from)
    private var zebraAt = 0.98f
    private var greyAt = -3.5f
    private var rawW = 0
    private var rawH = 0
    private var scopeTex = 0
    private var scopeSeen = 0
    private var scopeW = 0
    private var scopeH = 0
    private var scopeShown = false
    private var scopeBuf: ByteBuffer? = null
    private val scopeInfo = IntArray(2)
    // the magnifier: its factor (1: whole), the point of the picture (fractions) at the middle, the
    // exposure (middle grey to 18%); the raw window's texture, its latest, its place, the colour
    // matrix (column by column, as GL takes it)
    private var mag = 1f
    private var magX = 0.5f
    private var magY = 0.5f
    private var magExposure = 2f
    // (the player's shoulder for that exposure (setDisplay's): straight to the knee, then easing so
    // the clip lands on white)
    private var magKnee = 1f
    private var magTop = 1f
    private var magA = 1f
    private var magSpan = 1f
    // the screen wide-colour: the surface Display P3's, if EGL can tag it (setUp)
    private val wide = Screens.kind(context) != SCREEN_SRGB
    private var p3 = false
    private val magMatrixGl = FloatArray(9)
    private var rawTex = 0
    private var rawSeen = 0
    private var rawTexW = 0
    private var rawTexH = 0
    private var rawShown = false
    private var rawBuf: ByteBuffer? = null
    private val rawInfo = IntArray(6)
    private val rawMatrix = FloatArray(9)
    private val rawMatrixGl = FloatArray(9)

    init {
        holder.addCallback(this)
        gl.post { setUp() }
    }

    // --- from the UI thread or the camera's worker ---

    // A session about to change (another lens, size or rate; the first one): the frames from now
    // until the new one's first are not drawn, the last one drawn stays
    fun beginSwitch() = gl.post {
        rawShown = false   // (the magnifier's window the old session's: not drawn over the new one)
        switching = true
        switchStart = SystemClock.uptimeMillis()
        boundaryNs = -1
    }

    // The stream's size for the next session: before it's made (the camera's worker; on the GL
    // thread, waited for: never on a texture release() has let go of)
    fun setBufferSize(w: Int, h: Int) {
        val done = java.util.concurrent.CountDownLatch(1)
        if (gl.post { texture?.setDefaultBufferSize(w, h); done.countDown() })   // (false: released)
            done.await(500, java.util.concurrent.TimeUnit.MILLISECONDS)
    }

    // The new session made: its frames are those after `boundary` (its sensor timestamp), its
    // shape w x h
    fun endSwitch(w: Int, h: Int, boundary: Long) = gl.post {
        nextW = w
        nextH = h
        boundaryNs = boundary
    }

    // The aid over the picture: 0 none, 1 zebras (from `zebra` of the white level), 2 false colour
    // (middle grey `grey` stops under the clip)
    fun setAid(mode: Int, zebra: Float, grey: Float) = gl.post {
        aid = mode
        zebraAt = zebra
        greyAt = grey
        if (mode == 0) scopeShown = false
        draw()
    }

    // Focus peaking: the edges as strong as `at` (a Sobel filter's, of the stream's luminance) in
    // the colour `rgb`; null: off
    fun setPeaking(rgb: FloatArray?, at: Float) = gl.post {
        peakRgb = rgb
        peakAt = at
        draw()
    }

    // The magnifier: `factor` times (1: whole) about a point of the picture (fractions), drawn from the
    // raw frames' window (Native.takeRawWindow; the stream's, enlarged, until the first comes), its
    // exposure middle grey `grey` stops under the clip brought to 18%
    fun setMagnify(factor: Float, x: Float, y: Float, grey: Float) = gl.post {
        mag = factor
        magX = x
        magY = y
        val k = 0.18 / Math.pow(2.0, grey.toDouble().coerceIn(-8.0, -1.0))
        magExposure = k.toFloat()
        magTop = k.toFloat()
        if (k <= 1) {
            magKnee = magTop
            magA = 1f
            magSpan = 1f
        } else {
            val knee = minOf(0.6, k * 0.5)
            val a = 1 / (1 - knee)
            magKnee = knee.toFloat()
            magA = a.toFloat()
            magSpan = (1 - Math.exp(-a * (k - knee))).toFloat()
        }
        if (factor <= 1) rawShown = false
        draw()
    }

    // The raw frame's size (the overlay's cells are of it)
    fun setRawSize(w: Int, h: Int) = gl.post {
        rawW = w
        rawH = h
    }

    // The part of the picture fitted to the view (fractions; full screen: the recorded area)
    fun setViewport(v: RectF) {
        val r = RectF(v)
        gl.post {
            viewport.set(r)
            draw()
        }
    }

    fun release() {
        gl.post {
            texture?.release()
            texture = null
            cameraSurface?.release()
            if (display != EGL14.EGL_NO_DISPLAY) {
                EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
                if (window != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, window)
                if (pbuffer != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, pbuffer)
                EGL14.eglDestroyContext(display, eglContext)
                EGL14.eglTerminate(display)
            }
            thread.quitSafely()
        }
    }

    // --- the view's surface ---

    override fun surfaceCreated(h: SurfaceHolder) {}

    override fun surfaceChanged(h: SurfaceHolder, format: Int, width: Int, height: Int) {
        val s = h.surface
        gl.post {
            dropWindow()
            if (display == EGL14.EGL_NO_DISPLAY || !s.isValid) return@post
            // (Display P3's, its values as they are: the shader makes them P3's; else as ever, sRGB's)
            if (p3) {
                window = EGL14.eglCreateWindowSurface(display, config, s,
                    intArrayOf(EGL_GL_COLORSPACE_KHR, EGL_GL_COLORSPACE_DISPLAY_P3_PASSTHROUGH_EXT, EGL14.EGL_NONE), 0)
                if (window == EGL14.EGL_NO_SURFACE) p3 = false
            }
            if (!p3) window = EGL14.eglCreateWindowSurface(display, config, s, intArrayOf(EGL14.EGL_NONE), 0)
            windowW = width
            windowH = height
            draw()
        }
    }

    override fun surfaceDestroyed(h: SurfaceHolder) {
        // (waits: the surface isn't drawn into once this returns)
        val done = java.util.concurrent.CountDownLatch(1)
        if (gl.post { dropWindow(); done.countDown() })   // (false: released, its thread gone)
            done.await(500, java.util.concurrent.TimeUnit.MILLISECONDS)
    }

    // --- the GL thread ---

    private fun dropWindow() {
        if (window == EGL14.EGL_NO_SURFACE) return
        EGL14.eglMakeCurrent(display, pbuffer, pbuffer, eglContext)
        EGL14.eglDestroySurface(display, window)
        window = EGL14.EGL_NO_SURFACE
    }

    private fun setUp() {
        display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
        val v = IntArray(2)
        EGL14.eglInitialize(display, v, 0, v, 1)
        val configs = arrayOfNulls<EGLConfig>(1)
        val n = IntArray(1)
        EGL14.eglChooseConfig(display, intArrayOf(
            EGL14.EGL_RED_SIZE, 8, EGL14.EGL_GREEN_SIZE, 8, EGL14.EGL_BLUE_SIZE, 8,
            EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT, EGL14.EGL_SURFACE_TYPE, EGL14.EGL_WINDOW_BIT or EGL14.EGL_PBUFFER_BIT,
            EGL14.EGL_NONE), 0, configs, 0, 1, n, 0)
        config = configs[0]
        p3 = wide && (EGL14.eglQueryString(display, EGL14.EGL_EXTENSIONS) ?: "").split(' ').contains("EGL_EXT_gl_colorspace_display_p3_passthrough")
        eglContext = EGL14.eglCreateContext(display, config, EGL14.EGL_NO_CONTEXT, intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE), 0)
        // (a surface of nothing: the context current with no window yet)
        pbuffer = EGL14.eglCreatePbufferSurface(display, config, intArrayOf(EGL14.EGL_WIDTH, 1, EGL14.EGL_HEIGHT, 1, EGL14.EGL_NONE), 0)
        EGL14.eglMakeCurrent(display, pbuffer, pbuffer, eglContext)

        val t = IntArray(1)
        GLES20.glGenTextures(1, t, 0)
        tex = t[0]
        GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, tex)
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_LINEAR)
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_LINEAR)
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_WRAP_S, GLES20.GL_CLAMP_TO_EDGE)
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_WRAP_T, GLES20.GL_CLAMP_TO_EDGE)
        program = makeProgram()
        // (each sampler its own texture unit from the start: the camera's 0, the overlay's 1; two
        // kinds on one unit and GL draws nothing)
        GLES20.glUseProgram(program)
        GLES20.glUniform1i(GLES20.glGetUniformLocation(program, "uImage"), 0)
        GLES20.glUniform1i(GLES20.glGetUniformLocation(program, "uScope"), 1)
        GLES20.glUniform1i(GLES20.glGetUniformLocation(program, "uRaw"), 2)
        // (the raw window's: its 16-bit values as two bytes, read exactly: nearest)
        GLES20.glGenTextures(1, t, 0)
        rawTex = t[0]
        GLES20.glActiveTexture(GLES20.GL_TEXTURE2)
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, rawTex)
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_NEAREST)
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_NEAREST)
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_WRAP_S, GLES20.GL_CLAMP_TO_EDGE)
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_WRAP_T, GLES20.GL_CLAMP_TO_EDGE)
        GLES20.glActiveTexture(GLES20.GL_TEXTURE0)
        GLES20.glGenTextures(1, t, 0)
        scopeTex = t[0]
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, scopeTex)
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_LINEAR)
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_LINEAR)
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_WRAP_S, GLES20.GL_CLAMP_TO_EDGE)
        GLES20.glTexParameteri(GLES20.GL_TEXTURE_2D, GLES20.GL_TEXTURE_WRAP_T, GLES20.GL_CLAMP_TO_EDGE)

        val st = SurfaceTexture(tex)
        st.setOnFrameAvailableListener({ frame() }, gl)
        texture = st
        val s = Surface(st)
        ui.post {
            cameraSurface = s
            onReady?.invoke()
        }
    }

    // a frame from the camera: taken (always, or the stream would stop), drawn unless switching
    private fun frame() {
        val st = texture ?: return
        st.updateTexImage()
        val ts = st.timestamp
        if (switching) {
            val late = SystemClock.uptimeMillis() - switchStart > 3000
            if (boundaryNs < 0 && !late) return            // (the new session not made yet)
            if (ts <= boundaryNs && !late) return          // (one of the old session's)
            switching = false
            if (nextW > 0) {   // (told each time: the marks over it change with the frame, if they do)
                shownW = nextW
                shownH = nextH
                val (w, h) = shownW to shownH
                ui.post { onShape?.invoke(w, h) }
            }
            if (late) Log.w(MainActivity.TAG, "preview: no new frame told apart in 3 s (timestamp $ts, boundary $boundaryNs)")
        }
        st.getTransformMatrix(matrix)
        ++frames
        if (aid != 0) takeOverlay()
        if (mag > 1) takeWindow()
        draw()
    }

    // the magnifier's latest raw window, if a new one: into its texture (two bytes a value: the
    // low as luminance, the high as alpha)
    private fun takeWindow() {
        if (rawW <= 0) return
        val need = (rawW / 2 + 16) * (rawH / 2 + 16) * 2   // (2x's window, the largest the camera makes at 2x and over)
        var buf = rawBuf
        if (buf == null || buf.capacity() < need) {
            buf = ByteBuffer.allocateDirect(need).order(ByteOrder.nativeOrder())
            rawBuf = buf
        }
        val n = Native.takeRawWindow(rawSeen, buf!!, rawInfo, rawMatrix)
        if (n == 0 || rawInfo[0] <= 0) return
        rawSeen = n
        val (w, h) = rawInfo[0] to rawInfo[1]
        buf.position(0)
        GLES20.glActiveTexture(GLES20.GL_TEXTURE2)
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, rawTex)
        GLES20.glPixelStorei(GLES20.GL_UNPACK_ALIGNMENT, 2)
        if (w != rawTexW || h != rawTexH) {
            GLES20.glTexImage2D(GLES20.GL_TEXTURE_2D, 0, GLES20.GL_LUMINANCE_ALPHA, w, h, 0, GLES20.GL_LUMINANCE_ALPHA, GLES20.GL_UNSIGNED_BYTE, buf)
            rawTexW = w
            rawTexH = h
        } else {
            GLES20.glTexSubImage2D(GLES20.GL_TEXTURE_2D, 0, 0, 0, w, h, GLES20.GL_LUMINANCE_ALPHA, GLES20.GL_UNSIGNED_BYTE, buf)
        }
        GLES20.glActiveTexture(GLES20.GL_TEXTURE0)
        for (r in 0 until 3) for (c in 0 until 3) rawMatrixGl[c * 3 + r] = rawMatrix[r * 3 + c]
        if (rawMatrix.all { it == 0f }) for (i in 0 until 3) rawMatrixGl[i * 4] = 1f   // (none known: as it is)
        rawShown = true
    }

    // the raw frames' latest overlay, if a new one: into the texture
    private fun takeOverlay() {
        val need = maxOf(rawW / 4, 1) * maxOf(rawH / 4, 1) * 4
        if (rawW <= 0) return
        var buf = scopeBuf
        if (buf == null || buf.capacity() < need) {
            buf = ByteBuffer.allocateDirect(need).order(ByteOrder.nativeOrder())
            scopeBuf = buf
        }
        val n = Native.takeScopeOverlay(scopeSeen, buf!!, scopeInfo)
        if (n == 0 || scopeInfo[0] <= 0) return
        scopeSeen = n
        val (w, h) = scopeInfo[0] to scopeInfo[1]
        buf.position(0)
        GLES20.glActiveTexture(GLES20.GL_TEXTURE1)
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, scopeTex)
        if (w != scopeW || h != scopeH) {
            GLES20.glTexImage2D(GLES20.GL_TEXTURE_2D, 0, GLES20.GL_RGBA, w, h, 0, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, buf)
            scopeW = w
            scopeH = h
        } else {
            GLES20.glTexSubImage2D(GLES20.GL_TEXTURE_2D, 0, 0, 0, w, h, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, buf)
        }
        GLES20.glActiveTexture(GLES20.GL_TEXTURE0)
        scopeShown = true
    }

    // the frame in the picture's place: the stream turned upright (the texture's transform), as large
    // as fits, centred (as the overlay's frame lays itself out)
    private fun draw() {
        if (window == EGL14.EGL_NO_SURFACE || shownW <= 0 || frames == 0L) return
        EGL14.eglMakeCurrent(display, window, window, eglContext)
        GLES20.glViewport(0, 0, windowW, windowH)
        GLES20.glClearColor(0f, 0f, 0f, 1f)
        GLES20.glDisable(GLES20.GL_SCISSOR_TEST)   // (all of it cleared: the last frame's magnified may have left it on)
        GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT)
        // (the sensor's landscape shown portrait; the whole picture placed, past the window when a
        // part of it is fitted: the window cuts it)
        if (!CropOverlay.placePicture(windowW, windowH, shownW, shownH, viewport, placed)) return
        // (magnified: the picture `mag` times as large, the point at the middle where its middle was)
        // (magnified: drawn within the picture's place alone, the margins black as unmagnified:
        // the magnified stream would spill into them, Android's picture round the raw window's)
        if (mag > 1) {
            val sl = maxOf(0f, placed.left).toInt()
            val st = maxOf(0f, placed.top).toInt()
            val sr = minOf(windowW.toFloat(), placed.right).toInt()
            val sb = minOf(windowH.toFloat(), placed.bottom).toInt()
            if (sr > sl && sb > st) {
                GLES20.glEnable(GLES20.GL_SCISSOR_TEST)
                GLES20.glScissor(sl, windowH - sb, sr - sl, sb - st)   // (GL's: from the bottom)
            }
            val w = placed.width() * mag
            val h = placed.height() * mag
            val l = placed.centerX() - magX * w
            val t = placed.top + placed.height() / 2 - magY * h
            placed.set(l, t, l + w, t + h)
        }
        val x0 = placed.left / windowW * 2 - 1
        val x1 = placed.right / windowW * 2 - 1
        val y0 = 1 - placed.bottom / windowH * 2
        val y1 = 1 - placed.top / windowH * 2
        val quad = floatArrayOf(
            x0, y0, 0f, 0f,
            x1, y0, 1f, 0f,
            x0, y1, 0f, 1f,
            x1, y1, 1f, 1f)
        vertices.position(0)
        vertices.put(quad).position(0)
        GLES20.glUseProgram(program)
        GLES20.glActiveTexture(GLES20.GL_TEXTURE0)
        GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, tex)
        GLES20.glUniformMatrix4fv(GLES20.glGetUniformLocation(program, "uTex"), 1, false, matrix, 0)
        // the aid: the overlay's texture, the stream's part of the raw frame
        val on = if (aid != 0 && scopeShown) aid else 0
        GLES20.glUniform1f(GLES20.glGetUniformLocation(program, "uAid"), on.toFloat())
        GLES20.glActiveTexture(GLES20.GL_TEXTURE1)
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, scopeTex)
        GLES20.glUniform1i(GLES20.glGetUniformLocation(program, "uScope"), 1)
        GLES20.glActiveTexture(GLES20.GL_TEXTURE0)
        // (the stream's part of the raw frame: the aid's and the magnifier's)
        val ap = shownW.toFloat() / shownH
        val ar = if (rawH > 0) rawW.toFloat() / rawH else ap
        val (kx, ky) = if (ap < ar) ap / ar to 1f else 1f to ar / ap
        GLES20.glUniform2f(GLES20.glGetUniformLocation(program, "uCover"), kx, ky)
        // the magnifier's raw window
        // (only a window of the raw frame as it is now: one of another size (another lens, another
        // format) would land in the wrong place)
        val raw = mag > 1 && rawShown && rawTexW > 0 && rawInfo[4] == rawW && rawInfo[5] == rawH
        GLES20.glUniform1f(GLES20.glGetUniformLocation(program, "uRawOn"), if (raw) 1f else 0f)
        GLES20.glActiveTexture(GLES20.GL_TEXTURE2)
        GLES20.glBindTexture(GLES20.GL_TEXTURE_2D, rawTex)
        GLES20.glUniform1i(GLES20.glGetUniformLocation(program, "uRaw"), 2)
        GLES20.glActiveTexture(GLES20.GL_TEXTURE0)
        if (raw) {
            GLES20.glUniform2f(GLES20.glGetUniformLocation(program, "uRawSize"), rawW.toFloat(), rawH.toFloat())
            GLES20.glUniform4f(GLES20.glGetUniformLocation(program, "uWin"), rawInfo[2].toFloat(), rawInfo[3].toFloat(), rawTexW.toFloat(), rawTexH.toFloat())
            // (camera RGB to the screen's: sRGB's, then P3's; grey placed)
            for (i in 0 until 9) {
                val col = i / 3
                val row = i % 3
                var v = 0f
                for (j in 0 until 3) v += (if (p3) SRGB_TO_P3[row * 3 + j] else if (row == j) 1f else 0f) * rawMatrixGl[col * 3 + j]
                magMatrixGl[i] = v * magExposure
            }
            GLES20.glUniformMatrix3fv(GLES20.glGetUniformLocation(program, "uMat"), 1, false, magMatrixGl, 0)
            GLES20.glUniform4f(GLES20.glGetUniformLocation(program, "uShoulder"), magKnee, magTop, magA, magSpan)
        }
        if (on != 0) {
            GLES20.glUniform1f(GLES20.glGetUniformLocation(program, "uZebra"), zebraAt)
            GLES20.glUniform1f(GLES20.glGetUniformLocation(program, "uGrey"), greyAt)
            GLES20.glUniform1f(GLES20.glGetUniformLocation(program, "uDensity"), resources.displayMetrics.density)
        }
        // focus peaking: the stream's texel (the buffer's own way, the sensor's), its colour, its level
        val peak = peakRgb
        GLES20.glUniform1f(GLES20.glGetUniformLocation(program, "uPeak"), if (peak != null && shownW > 0) 1f else 0f)
        if (peak != null && shownW > 0) {
            GLES20.glUniform2f(GLES20.glGetUniformLocation(program, "uTexel"), 1f / shownW, 1f / shownH)
            GLES20.glUniform3f(GLES20.glGetUniformLocation(program, "uPeakRgb"), peak[0], peak[1], peak[2])
            GLES20.glUniform1f(GLES20.glGetUniformLocation(program, "uPeakAt"), peakAt)
        }
        GLES20.glUniform1i(GLES20.glGetUniformLocation(program, "uImage"), 0)
        GLES20.glUniform1f(GLES20.glGetUniformLocation(program, "uP3"), if (p3) 1f else 0f)
        val aPos = GLES20.glGetAttribLocation(program, "aPos")
        val aUv = GLES20.glGetAttribLocation(program, "aUv")
        vertices.position(0)
        GLES20.glVertexAttribPointer(aPos, 2, GLES20.GL_FLOAT, false, 16, vertices)
        GLES20.glEnableVertexAttribArray(aPos)
        vertices.position(2)
        GLES20.glVertexAttribPointer(aUv, 2, GLES20.GL_FLOAT, false, 16, vertices)
        GLES20.glEnableVertexAttribArray(aUv)
        GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP, 0, 4)
        // (presented when the camera's frame is: no queue of our own)
        EGLExt.eglPresentationTimeANDROID(display, window, SystemClock.elapsedRealtimeNanos())
        EGL14.eglSwapBuffers(display, window)
    }

    private fun makeProgram(): Int {
        fun shader(type: Int, src: String): Int {
            val s = GLES20.glCreateShader(type)
            GLES20.glShaderSource(s, src)
            GLES20.glCompileShader(s)
            val ok = IntArray(1)
            GLES20.glGetShaderiv(s, GLES20.GL_COMPILE_STATUS, ok, 0)
            if (ok[0] == 0) Log.e(MainActivity.TAG, "preview shader: " + GLES20.glGetShaderInfoLog(s))
            return s
        }
        val p = GLES20.glCreateProgram()
        GLES20.glAttachShader(p, shader(GLES20.GL_VERTEX_SHADER, """
            attribute vec2 aPos;
            attribute vec2 aUv;
            uniform mat4 uTex;
            varying vec2 vUv;
            void main() {
                gl_Position = vec4(aPos, 0.0, 1.0);
                vUv = (uTex * vec4(aUv, 0.0, 1.0)).xy;
            }"""))
        GLES20.glAttachShader(p, shader(GLES20.GL_FRAGMENT_SHADER, """
            #extension GL_OES_EGL_image_external : require
            precision highp float;
            uniform samplerExternalOES uImage;
            uniform sampler2D uScope;   // (the raw frame's cells: R luminance, stops; G the brightest channel, linear)
            uniform float uAid;         // (0 none, 1 zebras, 2 false colour)
            uniform vec2 uCover;
            uniform float uZebra;
            uniform float uGrey;
            uniform float uDensity;
            uniform sampler2D uRaw;     // (the magnifier's raw window: 16 bits as luminance (low) and alpha (high))
            uniform float uRawOn;
            uniform vec2 uRawSize;      // (the raw frame's)
            uniform vec4 uWin;          // (the window's place in it, its size; R at its corner)
            uniform mat3 uMat;          // (white-balanced camera RGB to the screen's linear, grey placed)
            uniform vec4 uShoulder;     // (knee, top (the clip), its ease's rate and span: the player's)
            uniform float uP3;          // (the surface Display P3's)
            uniform float uPeak;        // (focus peaking: 1 on)
            uniform vec2 uTexel;        // (the stream's texel)
            uniform vec3 uPeakRgb;
            uniform float uPeakAt;
            varying vec2 vUv;
            // sRGB's curve, both ways; sRGB's colours to the screen's (P3's: linear sRGB to linear P3,
            // the same curve)
            vec3 decode(vec3 v) { return mix(v / 12.92, pow((v + 0.055) / 1.055, vec3(2.4)), step(0.04045, v)); }
            vec3 encode(vec3 v) {
                v = clamp(v, 0.0, 1.0);
                return mix(v * 12.92, 1.055 * pow(v, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, v));
            }
            const mat3 kToP3 = mat3(0.8224621, 0.0331941, 0.0170827, 0.1775380, 0.9668058, 0.0723974, 0.0, 0.0, 0.9105199);
            vec3 screen(vec3 v) { return uP3 > 0.5 ? encode(kToP3 * decode(v)) : v; }
            float Y(vec2 at) { return dot(texture2D(uImage, at).rgb, vec3(0.2126, 0.7152, 0.0722)); }
            // the stream's edge here: its luminance's Sobel gradient
            float edge(vec2 at) {
                vec2 t = uTexel;
                float a = Y(at + vec2(-t.x, -t.y)), b = Y(at + vec2(0.0, -t.y)), c = Y(at + vec2(t.x, -t.y));
                float d = Y(at + vec2(-t.x, 0.0)), f = Y(at + vec2(t.x, 0.0));
                float g = Y(at + vec2(-t.x, t.y)), h = Y(at + vec2(0.0, t.y)), i = Y(at + vec2(t.x, t.y));
                float gx = (c + 2.0 * f + i) - (a + 2.0 * d + g);
                float gy = (g + 2.0 * h + i) - (a + 2.0 * b + c);
                return length(vec2(gx, gy));
            }
            // the picture so far, focus peaking over it
            vec4 peaked(vec4 c) {
                if (uPeak > 0.5 && edge(vUv) >= uPeakAt) c.rgb = screen(uPeakRgb);
                return c;
            }
            // a value of the window (1: the clip, times its white balance gain)
            float F(vec2 q) {
                vec4 t = texture2D(uRaw, (q + 0.5) / uWin.zw);
                return (t.r * 255.0 + t.a * 65280.0) * (4.0 / 65535.0);
            }
            // the raw window's pixel under this one, demosaiced (Malvar, He and Cutler's 5x5:
            // sharp, as a focus check wants), to the display's
            bool rawAt(vec2 uv, out vec3 rgb) {
                vec2 p = floor(((uv - 0.5) * uCover + 0.5) * uRawSize);
                vec2 q = p - uWin.xy;
                if (q.x < 2.0 || q.y < 2.0 || q.x > uWin.z - 3.0 || q.y > uWin.w - 3.0) return false;
                float C = F(q);
                float N = F(q + vec2(0.0, -1.0)), S = F(q + vec2(0.0, 1.0)), W = F(q + vec2(-1.0, 0.0)), E = F(q + vec2(1.0, 0.0));
                float NN = F(q + vec2(0.0, -2.0)), SS = F(q + vec2(0.0, 2.0)), WW = F(q + vec2(-2.0, 0.0)), EE = F(q + vec2(2.0, 0.0));
                float D = F(q + vec2(-1.0, -1.0)) + F(q + vec2(1.0, -1.0)) + F(q + vec2(-1.0, 1.0)) + F(q + vec2(1.0, 1.0));
                float cross = N + S + W + E, far = NN + SS + WW + EE;
                float atRB = (4.0 * C + 2.0 * cross - far) / 8.0;               // (G at R or B)
                float opposite = (6.0 * C + 2.0 * D - 1.5 * far) / 8.0;         // (B at R, R at B)
                float alongRow = (5.0 * C + 4.0 * (W + E) - D - (WW + EE) + 0.5 * (NN + SS)) / 8.0;
                float alongCol = (5.0 * C + 4.0 * (N + S) - D - (NN + SS) + 0.5 * (WW + EE)) / 8.0;
                vec2 k = mod(q, 2.0);
                vec3 c;
                if (k.x < 0.5 && k.y < 0.5) c = vec3(C, atRB, opposite);        // R
                else if (k.x > 0.5 && k.y > 0.5) c = vec3(opposite, atRB, C);   // B
                else if (k.y < 0.5) c = vec3(alongRow, C, alongCol);            // G on R's row
                else c = vec3(alongCol, C, alongRow);                           // G on B's row
                // (as the player's: each at most the clip, to the screen's colours, the shoulder on
                // the brightest (the hue kept), sRGB's curve)
                vec3 s = max(uMat * clamp(c, 0.0, 1.0), 0.0);
                float mx = max(s.r, max(s.g, s.b));
                if (mx > uShoulder.x) {
                    float knee = uShoulder.x;
                    s *= mx >= uShoulder.y ? 1.0 / mx : (knee + (1.0 - knee) * (1.0 - exp(-uShoulder.z * (mx - knee))) / uShoulder.w) / mx;
                }
                rgb = encode(s);
                return true;
            }
            void main() {
                vec4 c = texture2D(uImage, vUv);
                c.rgb = screen(c.rgb);
                if (uRawOn > 0.5) {
                    vec3 r;
                    if (rawAt(vUv, r)) c = vec4(r, 1.0);
                }
                if (uAid < 0.5) { gl_FragColor = peaked(c); return; }
                vec4 o = texture2D(uScope, (vUv - 0.5) * uCover + 0.5);
                bool clipped = o.r > 0.996;
                if (uAid < 1.5) {
                    // zebras: diagonal stripes, white from the level asked, red where clipped
                    float k = mod((gl_FragCoord.x + gl_FragCoord.y) / uDensity, 6.0);
                    if ((clipped || o.g >= uZebra) && k < 2.0) c.rgb = clipped ? screen(vec3(1.0, 0.15, 0.1)) : vec3(1.0);
                    gl_FragColor = peaked(c);
                    return;
                }
                // false colour: stops under the clip; grey's the middle; the rest a grey picture
                float st = o.r * 12.0 - 12.0;
                float rel = st - uGrey;
                vec3 v = vec3(dot(c.rgb, vec3(0.2126, 0.7152, 0.0722)) * 0.85);
                if (clipped) v = screen(vec3(1.0, 0.0, 0.0));
                else if (st > -1.0) v = screen(vec3(1.0, 0.92, 0.0));
                else if (rel > 0.5 && rel < 1.5) v = screen(vec3(1.0, 0.55, 0.75));
                else if (rel > -0.5 && rel < 0.5) v = screen(vec3(0.25, 0.85, 0.25));
                else if (st < -9.0) v = screen(vec3(0.55, 0.1, 0.8));
                else if (st < -8.0) v = screen(vec3(0.15, 0.35, 1.0));
                gl_FragColor = peaked(vec4(v, 1.0));
            }"""))
        GLES20.glLinkProgram(p)
        return p
    }
}

// (EGL_KHR_gl_colorspace's and EGL_EXT_gl_colorspace_display_p3_passthrough's)
private const val EGL_GL_COLORSPACE_KHR = 0x309D
private const val EGL_GL_COLORSPACE_DISPLAY_P3_PASSTHROUGH_EXT = 0x3490
// linear sRGB to linear Display P3 (row by row; core/play's)
private val SRGB_TO_P3 = floatArrayOf(0.8224621f, 0.1775380f, 0f, 0.0331941f, 0.9668058f, 0f, 0.0170827f, 0.0723974f, 0.9105199f)
