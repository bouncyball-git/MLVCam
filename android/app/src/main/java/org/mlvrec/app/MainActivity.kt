// mlvrec's one screen: the preview, record (MLV) and still (DNG) buttons, the recording's mode
// (the sensor's RAW16 output, its frame rate, a crop, 2x2 binning, LJ92) and its figures. The
// camera itself is native (Native.kt); every native call that can take a while (opening the
// camera) runs on one worker thread, in order; a recording's stop on a thread of its own.
//
// SPDX-License-Identifier: GPL-2.0-or-later
package org.mlvrec.app

import android.Manifest
import android.app.Activity
import android.app.ActivityManager
import android.app.AlertDialog
import android.content.BroadcastReceiver
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbManager
import android.os.StatFs
import android.os.storage.StorageManager
import android.media.MediaScannerConnection
import android.net.Uri
import android.os.Environment
import android.provider.DocumentsContract
import android.provider.Settings
import android.content.Context
import android.content.SharedPreferences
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
import android.widget.AdapterView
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
    private lateinit var prefs: SharedPreferences
    private lateinit var preview: SurfaceView
    private lateinit var previewFrame: AspectFrame
    private lateinit var overlay: CropOverlay
    private lateinit var statusText: TextView
    private lateinit var recordButton: ImageButton
    private lateinit var codecSpinner: Spinner
    private var codec = 1   // CODECS' index: 0 packed, 1 LJ92, 2.. HTJ2K
    private lateinit var binBox: CheckBox
    private lateinit var soundBox: CheckBox
    private lateinit var losslessBox: CheckBox
    private lateinit var sizeSpinner: Spinner
    private lateinit var cropSpinner: Spinner
    private lateinit var fpsSpinner: Spinner
    private lateinit var exposureSpinner: Spinner
    private lateinit var isoSpinner: Spinner
    private lateinit var shutterSpinner: Spinner
    private lateinit var orientation: OrientationEventListener

    // the cameras with RAW output, and the chosen one's modes
    private var rawCameras = listOf<String>()
    private var cameraIndex = 0
    private var modes = CameraModes(emptyList(), emptyList(), 90, false)
    private var size = RawSize(0, 0, 30)   // the RAW16 output
    private var fps = 30
    private var crop = 0                   // CROPS' index
    private var exposureMode = 0           // 0 auto, 1 locked, 2 manual
    private var isoChoices = listOf(100)
    private var iso = 100
    private var shutter = 0                // SHUTTERS' index (0: 180 degrees)
    private var previewSize: Size? = null

    private var surfaceReady = false
    private var resumed = false
    @Volatile private var cameraOpen = false
    @Volatile private var recording = false
    @Volatile private var saving = false   // a recording's last frames being written
    private var lastStillShown = ""
    private var recordPath = ""
    private var dest = Destination("phone", File("/sdcard"), false)   // where recordings and stills go (chooseDestination)
    private var recordDest: Destination? = null                       // the recording's
    private var freeBytes = -1L                                         // dest's, lately (-1: unknown)
    private var ticks = 0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        setContentView(R.layout.main)
        prefs = getSharedPreferences("mlvrec", Context.MODE_PRIVATE)
        preview = findViewById(R.id.preview)
        previewFrame = findViewById(R.id.previewFrame)
        overlay = findViewById(R.id.overlay)
        statusText = findViewById(R.id.status)
        recordButton = findViewById(R.id.record)
        codecSpinner = findViewById(R.id.codec)
        binBox = findViewById(R.id.bin)
        soundBox = findViewById(R.id.sound)
        losslessBox = findViewById(R.id.stillLossless)
        sizeSpinner = findViewById(R.id.size)
        cropSpinner = findViewById(R.id.crop)
        fpsSpinner = findViewById(R.id.fps)
        exposureSpinner = findViewById(R.id.exposure)
        isoSpinner = findViewById(R.id.iso)
        shutterSpinner = findViewById(R.id.shutter)

        codec = prefs.getInt("codec", 1).coerceIn(0, CODECS.size - 1)
        binBox.isChecked = prefs.getBoolean("bin", false)
        losslessBox.isChecked = prefs.getBoolean("dngLossless", true)
        crop = prefs.getInt("crop", 0).coerceIn(0, CROPS.size - 1)
        codecSpinner.adapter = ArrayAdapter(this, R.layout.spinner_item, CODECS.map { it.label })
        codecSpinner.setSelection(codec)
        codecSpinner.onItemSelectedListener = onSelect { pos ->
            codec = pos
            prefs.edit().putInt("codec", pos).apply()
        }
        losslessBox.setOnCheckedChangeListener { _, on -> prefs.edit().putBoolean("dngLossless", on).apply() }
        binBox.setOnCheckedChangeListener { _, on -> prefs.edit().putBoolean("bin", on).apply(); updateOverlay() }
        soundBox.isChecked = prefs.getBoolean("sound", false)
        soundBox.setOnCheckedChangeListener { _, on ->
            prefs.edit().putBoolean("sound", on).apply()
            applySound()
        }
        cropSpinner.adapter = ArrayAdapter(this, R.layout.spinner_item, CROPS.map { it.label })
        cropSpinner.setSelection(crop)
        cropSpinner.onItemSelectedListener = onSelect { pos ->
            if (pos != crop) {
                crop = pos
                prefs.edit().putInt("crop", crop).apply()
                updateOverlay()
            }
        }
        sizeSpinner.onItemSelectedListener = onSelect { pos ->
            val s = modes.sizes.getOrNull(pos)
            if (s != null && s != size && !recording) {
                size = s
                prefs.edit().putString("size", "${s.width}x${s.height}").apply()
                fillFps()
                choosePreviewSize()
                reopen()
            }
        }
        fpsSpinner.onItemSelectedListener = onSelect { pos ->
            val f = fpsChoices().getOrNull(pos)
            if (f != null && f != fps && !recording) {
                fps = f
                prefs.edit().putInt("fps", f).apply()
                reopen()
            }
        }

        exposureMode = prefs.getInt("exposure", 0).coerceIn(0, 2)
        iso = prefs.getInt("iso", 100)
        shutter = prefs.getInt("shutter", 0).coerceIn(0, SHUTTERS.size - 1)
        exposureSpinner.adapter = ArrayAdapter(this, R.layout.spinner_item, listOf("auto", "lock AE/AF", "manual"))
        exposureSpinner.setSelection(exposureMode)
        exposureSpinner.onItemSelectedListener = onSelect { pos ->
            if (pos != exposureMode) {
                exposureMode = pos
                prefs.edit().putInt("exposure", pos).apply()
                applyExposure()
                val before = fps
                fillFps()   // (manual: rates the AE ranges don't have)
                if (fps != before) reopen()
            }
        }
        shutterSpinner.adapter = ArrayAdapter(this, R.layout.spinner_item, SHUTTERS.map { it.first })
        shutterSpinner.setSelection(shutter)
        shutterSpinner.onItemSelectedListener = onSelect { pos ->
            if (pos != shutter) {
                shutter = pos
                prefs.edit().putInt("shutter", pos).apply()
                applyExposure()
            }
        }
        isoSpinner.onItemSelectedListener = onSelect { pos ->
            val v = isoChoices.getOrNull(pos)
            if (v != null && v != iso) {
                iso = v
                prefs.edit().putInt("iso", v).apply()
                applyExposure()
            }
        }
        applyExposure()

        preview.holder.addCallback(this)
        recordButton.setOnClickListener { toggleRecording() }
        findViewById<ImageButton>(R.id.still).setOnClickListener { takeStill() }
        findViewById<Button>(R.id.switchCamera).setOnClickListener {
            if (!recording && rawCameras.size > 1) {
                cameraIndex = (cameraIndex + 1) % rawCameras.size
                prefs.edit().putString("camera", rawCameras[cameraIndex]).apply()
                loadModes()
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
        if (rawCameras.isEmpty()) {
            statusText.text = "No camera with RAW output on this phone."
            return
        }
        cameraIndex = rawCameras.indexOf(prefs.getString("camera", null)).coerceAtLeast(0)
        loadModes()
    }

    override fun onResume() {
        super.onResume()
        resumed = true
        orientation.enable()
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.CAMERA), 1)
        } else {
            applySound()   // (before the camera opens: it starts the microphone with it)
            openIfReady()
            chooseDestination()
            storageReady(true)
        }
        val f = IntentFilter().apply {
            for (a in listOf(Intent.ACTION_MEDIA_MOUNTED, Intent.ACTION_MEDIA_UNMOUNTED, Intent.ACTION_MEDIA_EJECT,
                    Intent.ACTION_MEDIA_REMOVED, Intent.ACTION_MEDIA_BAD_REMOVAL)) addAction(a)
            addDataScheme("file")
        }
        registerReceiver(mediaReceiver, f)
        ui.post(statusTick)
    }

    override fun onPause() {
        unregisterReceiver(mediaReceiver)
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
        if (requestCode == 2) {   // the microphone
            if (results.isNotEmpty() && results[0] == PackageManager.PERMISSION_GRANTED) applySound()
            else soundBox.isChecked = false
            return
        }
        if (results.isNotEmpty() && results[0] == PackageManager.PERMISSION_GRANTED) openIfReady()
        else statusText.text = "mlvrec needs the camera."
    }

    // The microphone as the box says (asked for the first time it's on)
    private fun applySound() {
        val on = soundBox.isChecked
        if (on && checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.RECORD_AUDIO), 2)
            return
        }
        worker.execute {
            if (!Native.setSound(on)) {
                val e = Native.lastError()
                ui.post { toast("Sound: $e") }
            }
        }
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

    // --- the camera and its modes ---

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

    // The chosen camera's RAW16 outputs and frame rates; the saved choices where it has them
    private fun loadModes() {
        val id = rawCameras.getOrNull(cameraIndex) ?: return
        modes = CameraModes.of(getSystemService(Context.CAMERA_SERVICE) as CameraManager, id)
        val saved = prefs.getString("size", "")
        size = modes.sizes.firstOrNull { "${it.width}x${it.height}" == saved } ?: modes.sizes.firstOrNull() ?: RawSize(0, 0, 30)
        sizeSpinner.adapter = ArrayAdapter(this, R.layout.spinner_item, modes.sizes.map { it.label })
        sizeSpinner.setSelection(modes.sizes.indexOf(size).coerceAtLeast(0))
        fillFps()
        fillIso()
        choosePreviewSize()
    }

    // The frame rates the camera holds steady (fixed AE ranges) up to the output's fastest
    // (manual exposure sets the frame duration itself: any of the usual rates)
    private fun fpsChoices(): List<Int> {
        val all = if (exposureMode == 2 && modes.manual) (modes.fixedFps + listOf(24, 25, 30, 48, 50, 60)).distinct().sorted() else modes.fixedFps
        return all.filter { it <= size.maxFps }.ifEmpty { listOf(size.maxFps) }
    }

    private fun fillFps() {
        val choices = fpsChoices()
        val saved = prefs.getInt("fps", 30)
        fps = choices.lastOrNull { it <= saved } ?: choices.first()
        fpsSpinner.adapter = ArrayAdapter(this, R.layout.spinner_item, choices.map { "$it fps" })
        fpsSpinner.setSelection(choices.indexOf(fps))
    }

    // ISO in third stops within the camera's range
    private fun fillIso() {
        isoChoices = ISOS.filter { it >= modes.isoMin && it <= modes.isoMax }.ifEmpty { listOf(100) }
        iso = isoChoices.minByOrNull { abs(it - iso) }!!
        isoSpinner.adapter = ArrayAdapter(this, R.layout.spinner_item, isoChoices.map { "ISO $it" })
        isoSpinner.setSelection(isoChoices.indexOf(iso))
    }

    private fun applyExposure() {
        val manual = exposureMode == 2
        isoSpinner.isEnabled = manual
        shutterSpinner.isEnabled = manual
        val ns = SHUTTERS[shutter].second
        worker.execute {
            if (!Native.setExposure(exposureMode, iso, ns)) {
                val e = Native.lastError()
                ui.post { toast("Exposure: $e") }
            }
        }
    }

    // The preview: the largest size of the raw frame's aspect up to 1920 x 1080
    private fun choosePreviewSize() {
        val id = rawCameras.getOrNull(cameraIndex) ?: return
        val cm = getSystemService(Context.CAMERA_SERVICE) as CameraManager
        val map = cm.getCameraCharacteristics(id).get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP) ?: return
        val aspect = if (size.height > 0) size.width.toDouble() / size.height else 4.0 / 3
        val sizes = map.getOutputSizes(SurfaceHolder::class.java) ?: return
        val fit = sizes.filter { it.width <= 1920 && it.height <= 1080 }
        val chosen = fit.filter { abs(it.width.toDouble() / it.height - aspect) < 0.02 }.maxByOrNull { it.width * it.height }
            ?: fit.maxByOrNull { it.width * it.height } ?: sizes.last()
        if (chosen != previewSize) {
            surfaceReady = false
            previewSize = chosen
            preview.holder.setFixedSize(chosen.width, chosen.height)
        }
        previewFrame.setAspect(chosen.height, chosen.width)   // (the sensor's landscape, shown portrait)
    }

    private fun openIfReady() {
        if (!resumed || !surfaceReady || cameraOpen || rawCameras.isEmpty()) return
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) return
        val id = rawCameras[cameraIndex]
        val (w, h, f) = Triple(size.width, size.height, fps)
        val surface = preview.holder.surface
        cameraOpen = true
        worker.execute {
            // a camera just let go of (another app, our last process) can be busy for a moment
            var e = ""
            for (attempt in 0 until 5) {
                if (!cameraOpen) return@execute
                if (Native.open(id, Build.MANUFACTURER, Build.MODEL, f, w, h, surface)) {
                    ui.post { updateOverlay() }
                    return@execute
                }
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

    // --- the recording's frame ---

    private val bin get() = if (binBox.isChecked) 2 else 1

    // {width, height, x, y} of the recording in the raw frame, for the crop chosen (null: no camera)
    private fun recordArea(): IntArray? {
        val full = Native.recordArea(0, 0, bin)
        if (full[4] == 0) return null
        val (w, h) = CROPS[crop].size(full[0], full[1])
        return Native.recordArea(w, h, bin)
    }

    private fun updateOverlay() {
        val a = recordArea() ?: return
        overlay.show(a[2], a[3], a[0] * bin, a[1] * bin, size.width, size.height, modes.sensorOrientation, modes.front)
    }

    // --- recording and stills ---

    // DCIM/mlvrec on the destination (shared: the gallery, a computer over USB)
    private fun outputDir(d: Destination = dest): File {
        val dir = File(d.root, "DCIM/mlvrec")
        if (d.drive == null) dir.mkdirs()
        return dir
    }

    // A USB drive: granted once (the document picker), then used whenever it's there
    private var askedDrive = false   // (this plugging in)
    private var lastPlugged = false
    private fun savedDrive(): Drive? = prefs.getString("driveTree", null)?.let { Drive(contentResolver, Uri.parse(it)) }

    private fun askForDrive() {
        askedDrive = true
        AlertDialog.Builder(this)
            .setTitle("USB drive")
            .setMessage("To record to the USB drive, choose it (its top folder: the files go in DCIM/mlvrec on it) on the next screen and allow access.")
            .setPositiveButton("Choose") { _, _ ->
                @Suppress("DEPRECATION")
                startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).addFlags(
                    Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION or
                        Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION), REQUEST_DRIVE)
            }
            .setNegativeButton("Not now", null)
            .show()
    }

    @Deprecated("startActivityForResult's")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        @Suppress("DEPRECATION")
        super.onActivityResult(requestCode, resultCode, data)
        val tree = data?.data
        if (requestCode != REQUEST_DRIVE || resultCode != RESULT_OK || tree == null) return
        if (DocumentsContract.getTreeDocumentId(tree).startsWith("primary:")) {   // (the phone's own storage)
            toast("That's on the phone: choose the USB drive (☰ menu)")
            return
        }
        contentResolver.takePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION or Intent.FLAG_GRANT_WRITE_URI_PERMISSION)
        prefs.edit().putString("driveTree", tree.toString()).apply()
        Log.i(TAG, "drive granted: $tree")
        if (!recording) chooseDestination()
    }

    // Every 2 s (not while recording): a drive plugged in or out
    private fun checkDrive() {
        val plugged = Drive.storagePlugged(getSystemService(UsbManager::class.java))
        if (!plugged) askedDrive = false
        if (plugged != lastPlugged) Log.i(TAG, "USB storage ${if (plugged) "plugged in" else "out"}")
        lastPlugged = plugged
        val d = dest.drive
        if (d != null) {
            if (d.label() == null) chooseDestination()
        } else if (plugged && !dest.removable) {
            chooseDestination()
        }
    }

    // A USB drive (or a card) if one is mounted and can be written, as a camera records to its
    // card; else the phone
    private fun chooseDestination() {
        @Suppress("DEPRECATION")
        val phone = Destination("phone", Environment.getExternalStorageDirectory(), false)
        var chosen = phone
        if (Build.VERSION.SDK_INT >= 30) {
            val sm = getSystemService(StorageManager::class.java)
            for (v in sm.storageVolumes) {
                val dir = v.directory ?: continue
                if (!v.isRemovable || v.state != Environment.MEDIA_MOUNTED) continue
                val d = Destination(v.getDescription(this), dir, true)
                if (canWrite(d)) {
                    chosen = d
                    break
                }
                Log.w(TAG, "can't write to ${d.root}")
                toast("Can't write to ${d.label}: recording to the phone")
            }
        }
        if (chosen === phone) {   // a USB drive (shown to apps through documents only)
            val drive = savedDrive()?.takeIf { !DocumentsContract.getTreeDocumentId(it.tree).startsWith("primary:") }
            val label = drive?.label()
            if (drive != null && label != null) {
                chosen = Destination(label, File("/usb"), true, drive)
            } else if (!askedDrive && resumed && Drive.storagePlugged(getSystemService(UsbManager::class.java))) {
                askForDrive()
            }
        }
        if (!chosen.same(dest)) {
            dest = chosen
            Log.i(TAG, "recording to ${dest.label} (${dest.drive?.tree ?: dest.root})")
            if (dest.removable) toast("Recording to ${dest.label}")
        }
        updateFree(true)
    }

    private fun canWrite(d: Destination): Boolean {
        if (d.drive != null) return d.drive.label() != null
        val probe = File(outputDir(d), ".probe.MLV")
        val ok = try {
            probe.createNewFile() || probe.exists()
        } catch (e: java.io.IOException) {
            false
        }
        probe.delete()
        return ok
    }

    // (a drive's: only when asked, a file made for it)
    private fun updateFree(drive: Boolean = false) {
        val d = dest.drive
        if (d != null) {
            if (drive) freeBytes = d.freeBytes()
            return
        }
        freeBytes = try { StatFs(dest.root.path).availableBytes } catch (e: IllegalArgumentException) { -1L }
    }

    // A drive mounted, ejected or pulled out: the destination again; the recording on it stopped
    // first (an eject asked for: its files closed while it is still there)
    private val mediaReceiver = object : BroadcastReceiver() {
        override fun onReceive(c: Context, i: Intent) {
            Log.i(TAG, "${i.action} ${i.data}")
            val gone = i.action != Intent.ACTION_MEDIA_MOUNTED
            val path = i.data?.path ?: ""
            val r = recordDest
            if (gone && recording && r != null && r.removable && path.startsWith(r.root.path)) {
                toast("${r.label} is going: recording stopped")
                stopRecording()
            }
            if (!recording) chooseDestination()
        }
    }

    // Whether files can be written there (an MLV too: not a media type Android knows); if not,
    // asks for "all files access" (Android 11 on)
    private var askedStorage = false
    private fun storageReady(ask: Boolean): Boolean {
        if (canWrite(dest)) return true
        if (dest.removable) {   // (gone since): the phone
            chooseDestination()
            if (canWrite(dest)) return true
        }
        if (ask && Build.VERSION.SDK_INT >= 30 && !Environment.isExternalStorageManager() && !askedStorage) {
            askedStorage = true
            AlertDialog.Builder(this)
                .setTitle("Storage")
                .setMessage("mlvrec records to DCIM/mlvrec. Android lets an app write MLV files there only with \"All files access\": allow it on the next screen.")
                .setPositiveButton("Open settings") { _, _ ->
                    startActivity(Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION, Uri.parse("package:$packageName")))
                }
                .setNegativeButton("Not now", null)
                .show()
        } else if (ask) {
            toast("Can't write to ${outputDir()}")
        }
        return false
    }

    // Into the media index (the gallery, MTP over USB): a still, or a recording's files
    private fun scan(path: String) {
        val f = File(path)
        val base = f.nameWithoutExtension
        val files = if (f.extension.equals("MLV", true))
            f.parentFile?.listFiles { x -> x.nameWithoutExtension == base }?.map { it.absolutePath } ?: listOf(path)
        else listOf(path)
        MediaScannerConnection.scanFile(this, files.toTypedArray(), null, null)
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
        if (!storageReady(true)) return
        val a = recordArea() ?: return
        val path = File(outputDir(), "M${stamp()}.MLV").absolutePath
        recordPath = path
        recordDest = dest
        // a drive may be FAT32 (no file of 4 GB): split under it there, as ML on a card (.M00, .M01...)
        val split = if (dest.removable) (4L shl 30) - (1L shl 20) else 0L
        val c = codec
        val b = bin
        val ring = ringMb()
        recording = true
        recordButton.isActivated = true
        setModeControls(false)
        worker.execute {
            if (!Native.startRecording(path, a[0], a[1], b, c, false, ring, split, recordDest?.drive)) {
                val e = Native.lastError()
                recording = false
                ui.post { recordButton.isActivated = false; setModeControls(true); toast("Record: $e") }
            }
        }
    }

    // On a thread of its own: the camera (preview, stills) goes on while the last frames are written
    private fun stopRecording() {
        recording = false
        saving = true
        recordButton.isActivated = false
        setModeControls(true)
        worker.execute {   // (after a start still queued)
            Thread {
                val t0 = System.nanoTime()
                val ok = Native.stopRecording()
                val e = if (ok) "" else Native.lastError()
                Log.i(TAG, "stop took ${(System.nanoTime() - t0) / 1000000} ms")
                saving = false
                val path = recordPath
                val where = recordDest ?: dest
                ui.post {
                    if (path.isNotEmpty() && where.drive == null) scan(path)
                    toast(if (ok) "Saved in ${where.label}: DCIM/mlvrec" else "Recording failed: $e")
                    if (!recording) chooseDestination()
                }
            }.start()
        }
    }

    private fun setModeControls(on: Boolean) {
        for (v in listOf<View>(sizeSpinner, cropSpinner, fpsSpinner, exposureSpinner, binBox, codecSpinner, soundBox, findViewById(R.id.switchCamera)))
            v.isEnabled = on
    }

    private fun takeStill() {
        if (!cameraOpen || !storageReady(true)) return
        val path = File(outputDir(), "IMG_${stamp()}_${System.currentTimeMillis() % 1000}.dng").absolutePath
        val lossless = losslessBox.isChecked
        val drive = dest.drive
        worker.execute {
            if (!Native.takeStill(path, lossless, drive)) {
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

    // MB/s a mode takes, about: the codec's bits a pixel at 10 bits (LJ92: real phone frames 3.9 to
    // 4.8; HTJ2K: photo-like frames), a bit more a bit of depth past 10; packed at its bits
    private fun estimateMBs(w: Int, h: Int, bits: Int): Double {
        val bpp = CODECS[codec].bitsPerPixel?.let { it + 0.7 * (bits - 10) } ?: bits.toDouble()
        return w.toDouble() * h * fps * bpp / 8 / 1e6
    }

    private fun showStatus() {
        val s = Status(Native.status())
        if (ticks % 4 == 0) updateFree()
        if (!s.recording && ticks % 8 == 0) checkDrive()
        if (!s.recording) ++ticks   // (recording: counted below)
        if (recording && s.recording && s.failed) {   // (the storage gone, full...)
            stopRecording()   // (its toast says why)
        }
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
            recordArea()?.let { a ->
                val bits = s.bits + if (bin == 2) 2 else 0
                val mbs = estimateMBs(a[0], a[1], bits)
                sb.append(String.format(Locale.US, "MLV %dx%d %d-bit%s %s  ≈%.0f MB/s\n", a[0], a[1], bits,
                    if (bin == 2) " binned" else "", CODECS[codec].label, mbs))
                val to = recordDest.takeIf { recording } ?: dest
                // (a drive's free space is from its start: the recording's bytes off it)
                val free = if (to.drive != null && s.recording) freeBytes - s.bytes else freeBytes
                if (free >= 0)
                    sb.append(String.format(Locale.US, "→ %s  %.1f GB free  ≈%d min\n", to.label,
                        free / 1e9, (free / 1e6 / mbs / 60).toLong()))
            }
            if (s.soundChannels > 0) {
                val bars = ((s.soundDb + 60) / 3).toInt().coerceIn(0, 20)
                sb.append(String.format(Locale.US, "sound %s %s %3.0f dB%s\n", if (s.soundChannels == 2) "stereo" else "mono",
                    "█".repeat(bars) + "·".repeat(20 - bars), s.soundDb.coerceAtLeast(-60.0),
                    if (s.soundOverruns > 0) "  lost ${s.soundOverruns}×" else ""))
            }
            if (s.recording) {
                val secs = s.recordSeconds.toInt()
                val mbps = if (s.recordSeconds > 0) s.bytes / s.recordSeconds / 1e6 else 0.0
                sb.append(String.format(Locale.US, "● REC %02d:%02d  %d frames  %d dropped  %.0f MB  %.0f MB/s\n",
                    secs / 60, secs % 60, s.written, s.dropped, s.bytes / 1e6, mbps))
                val capacity = if (s.encodeMs > 0) s.encoders * 1000 / s.encodeMs else 0.0
                sb.append(String.format(Locale.US, "buffer %.0f/%.0f MB  staging %d/%d  encode %.1f ms (≤%.0f fps)  no meta %d",
                    s.ringUsed / 1048576.0, s.ringSize / 1048576.0, s.stagingUsed, s.stagingSize, s.encodeMs, capacity, s.withoutMeta))
            }
            if (saving) sb.append("saving…\n")
            if (s.stillsPending > 0) sb.append("still…")
        }
        statusText.text = sb.toString().trimEnd()
        val still = Native.lastStill()
        if (still.isNotEmpty() && still != lastStillShown) {
            lastStillShown = still
            if (!still.startsWith("/usb/")) scan(still)
            toast("DNG: ${File(still).name}")
        }
        val err = if (s.open) Native.lastError() else ""
        if (err.isNotEmpty()) toast(err)
    }

    private fun toast(text: String) = Toast.makeText(this, text, Toast.LENGTH_SHORT).show()

    private fun onSelect(f: (Int) -> Unit) = object : AdapterView.OnItemSelectedListener {
        override fun onItemSelected(p: AdapterView<*>?, v: View?, pos: Int, id: Long) = f(pos)
        override fun onNothingSelected(p: AdapterView<*>?) {}
    }

    companion object {
        const val TAG = "mlvrec"
        const val REQUEST_DRIVE = 3
    }
}

// A crop of the recording's frame (after binning): its size from the largest one there is
// Where recordings go: the phone's shared storage, or a removable drive's root
// (drive: a USB drive's folder through documents, root then only names the files)
data class Destination(val label: String, val root: File, val removable: Boolean, val drive: Drive? = null) {
    fun same(o: Destination) = label == o.label && root == o.root && drive?.tree == o.drive?.tree
}

class Crop(val label: String, val size: (Int, Int) -> Pair<Int, Int>)

private fun aspect(label: String, a: Double) = Crop(label) { w, h ->
    if (w / a <= h) Pair(w, (w / a).toInt()) else Pair((h * a).toInt(), h)
}

private fun fixed(label: String, cw: Int, ch: Int) = Crop(label) { w, h -> Pair(minOf(cw, w), minOf(ch, h)) }

val CROPS = listOf(
    Crop("full") { w, h -> Pair(w, h) },
    aspect("16:9", 16.0 / 9),
    aspect("2.39:1", 2.39),
    fixed("3840×2160", 3840, 2160),
    fixed("2560×1440", 2560, 1440),
    fixed("1920×1080", 1920, 1080),
)

// The frames' codecs (native: RecordOptions.codec), with their bits a pixel at 10 bits, about (null: packed)
class Codec(val label: String, val bitsPerPixel: Double?)
val CODECS = listOf(Codec("packed", null), Codec("LJ92", 4.5), Codec("HTJ2K low", 1.0), Codec("HTJ2K med", 1.7),
    Codec("HTJ2K high", 2.4), Codec("HTJ2K v.high", 3.1))

val ISOS = listOf(25, 32, 40, 50, 64, 80, 100, 125, 160, 200, 250, 320, 400, 500, 640, 800, 1000, 1250, 1600, 2000, 2500,
    3200, 4000, 5000, 6400, 8000, 10000)

// Shutter choices: (label, ns; 0: half the frame, 180 degrees)
val SHUTTERS = listOf("180°" to 0L) + listOf(24, 25, 30, 40, 48, 50, 60, 80, 100, 120, 125, 160, 200, 250, 320, 400, 500, 640, 800,
    1000, 1250, 1600, 2000, 4000, 8000).map { "1/$it" to 1_000_000_000L / it }

data class RawSize(val width: Int, val height: Int, val maxFps: Int) {
    val label get() = "${width}×$height"
}

// A camera's RAW16 outputs (largest first) with their fastest frame rate, its fixed AE frame rates
class CameraModes(val sizes: List<RawSize>, val fixedFps: List<Int>, val sensorOrientation: Int, val front: Boolean,
                  val manual: Boolean = false, val isoMin: Int = 100, val isoMax: Int = 100) {
    companion object {
        fun of(cm: CameraManager, id: String): CameraModes {
            val c = cm.getCameraCharacteristics(id)
            val map = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
            val sizes = (map?.getOutputSizes(ImageFormat.RAW_SENSOR) ?: arrayOf()).map {
                val d = map!!.getOutputMinFrameDuration(ImageFormat.RAW_SENSOR, it)
                RawSize(it.width, it.height, if (d > 0) (1e9 / d + 0.01).toInt() else 30)
            }.sortedByDescending { it.width.toLong() * it.height }
            val fixed = (c.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES) ?: arrayOf())
                .filter { it.lower == it.upper }.map { it.upper }.distinct().sorted()
            val caps = c.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES) ?: intArrayOf()
            val isoRange = c.get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE)
            return CameraModes(sizes, fixed, c.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90,
                c.get(CameraCharacteristics.LENS_FACING) == CameraMetadata.LENS_FACING_FRONT,
                caps.contains(CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR),
                isoRange?.lower ?: 100, isoRange?.upper ?: 100)
        }
    }
}
