// The preview, drawn by us: the camera's preview stream into a texture of ours (a SurfaceTexture),
// drawn with OpenGL ES on a thread of its own into this view's surface, which fills the screen and
// never changes size. The picture's shape is ours to set, so a new lens, size or rate changes it
// without a layout or a surface's callbacks: the last frame stays on screen (frozen) from the
// switch's start until the new session's first frame, and the new shape comes with that frame (the
// frames' sensor timestamps tell the old session's from the new one's). Later: effects (peaking,
// zebra, false colour) as shaders here.
//
// SPDX-License-Identifier: GPL-2.0-or-later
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

    init {
        holder.addCallback(this)
        gl.post { setUp() }
    }

    // --- from the UI thread or the camera's worker ---

    // A session about to change (another lens, size or rate; the first one): the frames from now
    // until the new one's first are not drawn, the last one drawn stays
    fun beginSwitch() = gl.post {
        switching = true
        switchStart = SystemClock.uptimeMillis()
        boundaryNs = -1
    }

    // The stream's size for the next session: before it's made (the camera's worker)
    fun setBufferSize(w: Int, h: Int) {
        texture?.setDefaultBufferSize(w, h)
    }

    // The new session made: its frames are those after `boundary` (its sensor timestamp), its
    // shape w x h
    fun endSwitch(w: Int, h: Int, boundary: Long) = gl.post {
        nextW = w
        nextH = h
        boundaryNs = boundary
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
            window = EGL14.eglCreateWindowSurface(display, config, s, intArrayOf(EGL14.EGL_NONE), 0)
            windowW = width
            windowH = height
            draw()
        }
    }

    override fun surfaceDestroyed(h: SurfaceHolder) {
        // (waits: the surface isn't drawn into once this returns)
        val done = java.util.concurrent.CountDownLatch(1)
        gl.post { dropWindow(); done.countDown() }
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
        draw()
    }

    // the frame in the picture's place: the stream turned upright (the texture's transform), as large
    // as fits, centred (as the overlay's frame lays itself out)
    private fun draw() {
        if (window == EGL14.EGL_NO_SURFACE || shownW <= 0 || frames == 0L) return
        EGL14.eglMakeCurrent(display, window, window, eglContext)
        GLES20.glViewport(0, 0, windowW, windowH)
        GLES20.glClearColor(0f, 0f, 0f, 1f)
        GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT)
        // (the sensor's landscape shown portrait; the whole picture placed, past the window when a
        // part of it is fitted: the window cuts it)
        if (!CropOverlay.placePicture(windowW, windowH, shownW, shownH, viewport, placed)) return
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
            precision mediump float;
            uniform samplerExternalOES uImage;
            varying vec2 vUv;
            void main() { gl_FragColor = texture2D(uImage, vUv); }"""))
        GLES20.glLinkProgram(p)
        return p
    }
}
