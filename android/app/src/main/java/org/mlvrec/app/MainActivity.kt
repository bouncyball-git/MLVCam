// mlvrec's one screen: the preview, record (MLV) and still (DNG) buttons, the recording's figures.
// The camera itself is native (Native.kt); every native call that can take a while (opening the
// camera, stopping a recording: its last frames written) runs on one worker thread, in order.
//
// SPDX-License-Identifier: GPL-2.0-or-later
package org.mlvrec.app

import android.Manifest
import android.app.Activity
import android.app.ActivityManager
import android.content.Context
import android.content.pm.PackageManager
import android.graphics.ImageFormat
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.util.Size
import android.view.OrientationEventListener
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.view.WindowManager
import android.widget.ArrayAdapter
import android.widget.Button
import android.widget.CheckBox
import android.widget.ImageButton
import android.widget.Spinner
import android.widget.TextView
import android.widget.Toast
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors
import kotlin.math.abs

class MainActivity : Activity(), SurfaceHolder.Callback {
    private val worker = Executors.newSingleThreadExecutor()
    private val ui = Handler(Looper.getMainLooper())
    private lateinit var preview: SurfaceView
    private lateinit var previewFrame: AspectFrame
    private lateinit var statusText: TextView
    private lateinit var recordButton: ImageButton
    private lateinit var lj92Box: CheckBox
    private lateinit var losslessBox: CheckBox
    private lateinit var fpsSpinner: Spinner
    private lateinit var orientation: OrientationEventListener

    private var rawCameras = listOf<String>()
    private var cameraIndex = 0
    private var previewSize: Size? = null
    private var surfaceReady = false
    private var resumed = false
    @Volatile private var cameraOpen = false
    @Volatile private var recording = false
    @Volatile private var saving = false   // a recording's last frames being written
    private var lastStillShown = ""

    private val fpsChoices = listOf(24, 25, 30, 48, 50, 60)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        setContentView(R.layout.main)
        preview = findViewById(R.id.preview)
        previewFrame = findViewById(R.id.previewFrame)
        statusText = findViewById(R.id.status)
        recordButton = findViewById(R.id.record)
        lj92Box = findViewById(R.id.lj92)
        losslessBox = findViewById(R.id.stillLossless)
        fpsSpinner = findViewById(R.id.fps)
        fpsSpinner.adapter = ArrayAdapter(this, android.R.layout.simple_spinner_dropdown_item, fpsChoices.map { "$it fps" })
        fpsSpinner.setSelection(fpsChoices.indexOf(30))
        fpsSpinner.onItemSelectedListener = object : android.widget.AdapterView.OnItemSelectedListener {
            private var first = true
            override fun onItemSelected(p: android.widget.AdapterView<*>?, v: View?, pos: Int, id: Long) {
                if (first) { first = false; return }
                if (!recording) reopen()
            }
            override fun onNothingSelected(p: android.widget.AdapterView<*>?) {}
        }
        preview.holder.addCallback(this)
        recordButton.setOnClickListener { toggleRecording() }
        findViewById<ImageButton>(R.id.still).setOnClickListener { takeStill() }
        findViewById<Button>(R.id.switchCamera).setOnClickListener {
            if (!recording && rawCameras.size > 1) {
                cameraIndex = (cameraIndex + 1) % rawCameras.size
                choosePreviewSize()
                reopen()
            }
        }
        orientation = object : OrientationEventListener(this) {
            override fun onOrientationChanged(degrees: Int) {
                if (degrees != ORIENTATION_UNKNOWN) Native.setDeviceRotation(degrees)
            }
        }
        // edge to edge (Android 15+): the figures below the status bar, the buttons above the navigation bar
        val controls = findViewById<View>(R.id.controls)
        val controlsPadding = controls.paddingBottom
        findViewById<View>(R.id.root).setOnApplyWindowInsetsListener { _, insets ->
            val top: Int
            val bottom: Int
            if (Build.VERSION.SDK_INT >= 30) {
                val bars = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                top = bars.top
                bottom = bars.bottom
            } else {
                @Suppress("DEPRECATION")
                top = insets.systemWindowInsetTop
                @Suppress("DEPRECATION")
                bottom = insets.systemWindowInsetBottom
            }
            (statusText.layoutParams as ViewGroup.MarginLayoutParams).topMargin = top
            statusText.requestLayout()
            controls.setPadding(controls.paddingLeft, controls.paddingTop, controls.paddingRight, controlsPadding + bottom)
            insets
        }
        rawCameras = findRawCameras()
        if (rawCameras.isEmpty()) statusText.text = "No camera with RAW output on this phone."
        choosePreviewSize()
    }

    override fun onResume() {
        super.onResume()
        resumed = true
        orientation.enable()
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.CAMERA), 1)
        } else {
            openIfReady()
        }
        ui.post(statusTick)
    }

    override fun onPause() {
        resumed = false
        orientation.disable()
        ui.removeCallbacks(statusTick)
        closeCamera()
        super.onPause()
    }

    override fun onDestroy() {
        worker.shutdown()
        super.onDestroy()
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, results: IntArray) {
        if (results.isNotEmpty() && results[0] == PackageManager.PERMISSION_GRANTED) openIfReady()
        else statusText.text = "mlvrec needs the camera."
    }

    // --- the preview surface ---

    override fun surfaceCreated(holder: SurfaceHolder) {}

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        val size = previewSize ?: return
        surfaceReady = width == size.width && height == size.height   // (the fixed size has taken)
        openIfReady()
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        surfaceReady = false
        closeCamera()
    }

    // --- the camera ---

    private fun findRawCameras(): List<String> {
        val cm = getSystemService(Context.CAMERA_SERVICE) as CameraManager
        val ids = cm.cameraIdList.filter { id ->
            val c = cm.getCameraCharacteristics(id)
            val caps = c.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES) ?: intArrayOf()
            caps.contains(CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_RAW)
        }
        // back cameras first
        return ids.sortedBy { cm.getCameraCharacteristics(it).get(CameraCharacteristics.LENS_FACING) != CameraMetadata.LENS_FACING_BACK }
    }

    // The preview: the largest size of the raw frame's aspect up to 1920 x 1080
    private fun choosePreviewSize() {
        val id = rawCameras.getOrNull(cameraIndex) ?: return
        val cm = getSystemService(Context.CAMERA_SERVICE) as CameraManager
        val map = cm.getCameraCharacteristics(id).get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP) ?: return
        val raw = map.getOutputSizes(ImageFormat.RAW_SENSOR)?.maxByOrNull { it.width.toLong() * it.height } ?: return
        val aspect = raw.width.toDouble() / raw.height
        val sizes = map.getOutputSizes(SurfaceHolder::class.java) ?: return
        val fit = sizes.filter { it.width <= 1920 && it.height <= 1080 }
        val size = fit.filter { abs(it.width.toDouble() / it.height - aspect) < 0.02 }.maxByOrNull { it.width * it.height }
            ?: fit.maxByOrNull { it.width * it.height } ?: sizes.last()
        previewSize = size
        preview.holder.setFixedSize(size.width, size.height)
        previewFrame.setAspect(size.height, size.width)   // (the sensor's landscape, shown portrait)
    }

    private fun openIfReady() {
        if (!resumed || !surfaceReady || cameraOpen || rawCameras.isEmpty()) return
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) return
        val id = rawCameras[cameraIndex]
        val fps = fpsChoices[fpsSpinner.selectedItemPosition]
        val surface = preview.holder.surface
        cameraOpen = true
        worker.execute {
            // a camera just let go of (another app, our last process) can be busy for a moment
            var e = ""
            for (attempt in 0 until 5) {
                if (!cameraOpen) return@execute
                if (Native.open(id, Build.MANUFACTURER, Build.MODEL, fps, surface)) return@execute
                e = Native.lastError()
                Log.w(TAG, "open: $e")
                Thread.sleep(400)
            }
            cameraOpen = false
            ui.post { toast("Camera: $e") }
        }
    }

    private fun closeCamera() {
        if (!cameraOpen) return
        cameraOpen = false
        val wasRecording = recording
        recording = false
        recordButton.isActivated = false
        if (wasRecording) saving = true
        worker.execute {   // (the recording stopped first, then the camera: in order)
            if (wasRecording) {
                Native.stopRecording()
                saving = false
            }
            Native.close()
        }
    }

    private fun reopen() {
        closeCamera()
        openIfReady()
    }

    // --- recording and stills ---

    private fun outputDir(): File {
        val dir = File(getExternalFilesDir(null), "mlvrec")
        dir.mkdirs()
        return dir
    }

    private fun stamp(): String = SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date())

    // The ring: an eighth of the phone's memory, 128 to 768 MB
    private fun ringMb(): Int {
        val mi = ActivityManager.MemoryInfo()
        (getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager).getMemoryInfo(mi)
        return (mi.totalMem / 8 / (1 shl 20)).toInt().coerceIn(128, 768)
    }

    private fun toggleRecording() {
        if (!cameraOpen) return
        if (recording) return stopRecording()
        if (saving) return toast("Still saving the last recording…")
        val path = File(outputDir(), "M${stamp()}.MLV").absolutePath
        val lj92 = lj92Box.isChecked
        val ring = ringMb()
        recording = true
        recordButton.isActivated = true
        worker.execute {
            if (!Native.startRecording(path, lj92, false, ring, 0L)) {
                val e = Native.lastError()
                recording = false
                ui.post { recordButton.isActivated = false; toast("Record: $e") }
            }
        }
    }

    // On a thread of its own: the camera (preview, stills) goes on while the last frames are written
    private fun stopRecording() {
        recording = false
        saving = true
        recordButton.isActivated = false
        worker.execute {   // (after a start still queued)
            Thread {
                val t0 = System.nanoTime()
                val ok = Native.stopRecording()
                val e = if (ok) "" else Native.lastError()
                Log.i(TAG, "stop took ${(System.nanoTime() - t0) / 1000000} ms")
                saving = false
                ui.post { toast(if (ok) "Saved in ${outputDir()}" else "Recording failed: $e") }
            }.start()
        }
    }

    private fun takeStill() {
        if (!cameraOpen) return
        val path = File(outputDir(), "IMG_${stamp()}_${System.currentTimeMillis() % 1000}.dng").absolutePath
        val lossless = losslessBox.isChecked
        worker.execute {
            if (!Native.takeStill(path, lossless)) {
                val e = Native.lastError()
                ui.post { toast("Still: $e") }
            }
        }
    }

    // --- the figures ---

    private val statusTick = object : Runnable {
        override fun run() {
            showStatus()
            ui.postDelayed(this, 250)
        }
    }

    private var ticks = 0

    private fun showStatus() {
        val s = Status(Native.status())
        if (s.recording && ++ticks % 16 == 0)   // (every 4 s, for adb logcat)
            Log.i(TAG, String.format(Locale.US, "rec %.0f s: %d written, %d dropped, %.0f MB, buffer %.0f MB, staging %d, encode %.1f ms",
                s.recordSeconds, s.written, s.dropped, s.bytes / 1e6, s.ringUsed / 1048576.0, s.stagingUsed, s.encodeMs))
        val sb = StringBuilder()
        if (!s.open) {
            if (rawCameras.isNotEmpty()) sb.append("camera ${rawCameras.getOrNull(cameraIndex)} closed")
        } else {
            val shutter = if (s.exposureNs > 0) "1/${(1e9 / s.exposureNs).toInt()}" else "-"
            sb.append(String.format(Locale.US, "cam %s  RAW %dx%d %d-bit  %.1f/%d fps  ISO %d  %s\n",
                rawCameras.getOrNull(cameraIndex), s.rawWidth, s.rawHeight, s.bits, s.measuredFps, s.fps, s.iso, shutter))
            if (s.recording) {
                val secs = s.recordSeconds.toInt()
                val mbps = if (s.recordSeconds > 0) s.bytes / s.recordSeconds / 1e6 else 0.0
                sb.append(String.format(Locale.US, "● REC %02d:%02d  %d frames  %d dropped  %.0f MB  %.0f MB/s\n",
                    secs / 60, secs % 60, s.written, s.dropped, s.bytes / 1e6, mbps))
                sb.append(String.format(Locale.US, "buffer %.0f/%.0f MB  staging %d/%d  encode %.1f ms  no meta %d",
                    s.ringUsed / 1048576.0, s.ringSize / 1048576.0, s.stagingUsed, s.stagingSize, s.encodeMs, s.withoutMeta))
            }
            if (saving) sb.append("saving…\n")
            if (s.stillsPending > 0) sb.append("still…")
        }
        statusText.text = sb.toString()
        val still = Native.lastStill()
        if (still.isNotEmpty() && still != lastStillShown) {
            lastStillShown = still
            toast("DNG: ${File(still).name}")
        }
        val err = if (s.open) Native.lastError() else ""
        if (err.isNotEmpty()) toast(err)
    }

    private fun toast(text: String) = Toast.makeText(this, text, Toast.LENGTH_SHORT).show()

    companion object {
        const val TAG = "mlvrec"
    }
}
