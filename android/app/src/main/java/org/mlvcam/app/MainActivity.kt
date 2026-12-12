// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// MLVCam's one screen: the preview, record (MLV) and still (DNG) buttons, the recording's mode
// (the camera, the recorded frame, its frame rate, exposure, the codec) and its figures. The
// camera itself is native (Native.kt); every native call that can take a while (opening the
// camera) runs on one worker thread, in order; a recording's stop on a thread of its own.
package org.mlvcam.app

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
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import android.os.Build
import android.media.AudioDeviceInfo
import android.media.AudioDeviceCallback
import android.media.AudioManager
import android.os.Bundle
import android.os.SystemClock
import android.os.Handler
import android.os.Looper
import android.util.Log
import android.util.Size
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.OrientationEventListener
import android.view.ScaleGestureDetector
import android.view.View
import android.view.WindowInsets
import android.view.WindowManager
import android.widget.CheckBox
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.ThreadPoolExecutor
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicReference
import kotlin.math.abs
import kotlin.math.exp
import kotlin.math.ln
import kotlin.math.roundToInt
import kotlin.math.sqrt

class MainActivity : Activity() {
    // (one thread, in order; what comes once it's shut down, as the activity ends, dropped: a
    // callback or a post still on its way then would throw)
    private val worker = ThreadPoolExecutor(1, 1, 0L, TimeUnit.MILLISECONDS, LinkedBlockingQueue(), ThreadPoolExecutor.DiscardPolicy())
    private val ui = Handler(Looper.getMainLooper())
    private lateinit var prefs: SharedPreferences
    private lateinit var preview: PreviewView
    private lateinit var overlay: CropOverlay
    private lateinit var recordButton: RecordButton
    private lateinit var hud: Hud
    private lateinit var codecPill: Pill
    private var codec = 1   // CODECS' index: 0 uncompressed, 1 LJ92, 2 LJ92 fine, 3 LJ92 small
    private lateinit var soundBox: CheckBox
    private lateinit var lockBox: CheckBox
    private lateinit var lensChips: Pill
    private lateinit var formatPill: Pill
    private lateinit var fpsPill: Pill
    private lateinit var isoPill: Pill
    private lateinit var shutterPill: Pill
    private lateinit var focusChips: Pill
    private lateinit var focusScale: FocusScale
    private lateinit var orientation: OrientationEventListener

    // the cameras with RAW output, and the chosen one's modes
    private var cameras = listOf<CameraChoice>()
    private var forcedTurn: Int? = null
    private var lastDegrees = -1   // (the phone's, as last seen: the lock let go, the controls to it)
    private var cameraIndex = 0
    private var modes = CameraModes(emptyList(), emptyList(), 90, false, false, 100, 100, 0)
    private var format: Format? = null     // the recorded frame
    private val size get() = format?.raw ?: RawSize(0, 0, 30)   // its RAW16 output
    // a free format's crop: width, height and its centre off the output's (raw pixels; width 0: none
    // set yet), kept per lens and output; the shape its editing keeps (0: free)
    private var freeCrop = intArrayOf(0, 0, 0, 0)
    private var freeRatio = 0f
    private var rawBits = 10   // (the camera's, lately: the data rate's estimate)
    @Volatile private var wbIndex = 0    // WBS (the worker reads it, and wbR, wbB: applyWb)
    private var wbBoxX = 0.5f              // Manual's box: its centre (the raw frame's fractions)
    private var wbBoxY = 0.5f
    private var wbBoxSize = MEASURE_SIZE   // (its side, of the frame's height: a pinch sets it)
    private var lastAutoKelvin = 5600      // (auto's, lately: Manual's sliders start there)
    @Volatile private var wbR = 0f                 // Manual's neutral measured (R/G, B/G; 0: none yet)
    private val beeps by lazy { Beeps(this) }
    private val load by lazy { Load(this) }
    // the exposure aids and scopes (Assist): the aid (0 off, 1 zebras, 2 false colour), zebras'
    // start, middle grey, the scope (0 none, 1 histogram, 2 waveform, 3 parade, 4 vectorscope)
    private var aid = 0
    private var zebraIndex = 1
    private var greyIndex = 1
    private var scopeKind = 0
    private var gridIndex = 0   // (Assist.GRIDS)
    private var spiralWay = 0   // (the golden spiral's: 0..3)
    private var magnifier = Defaults.MAGNIFIER   // (Assist.MAGNIFIERS: 0 from the RAW, 1 Android's)
    private var peaking = 0     // (Assist.PEAKING: 0 off, else its colour)
    private var peakLevel = 1   // (Assist.PEAK_LEVELS)
    private var scopesSent = ""   // (the camera's sounds)
    // (a focus asked for, by a tap or AF-S: its sound as it's found, or not; never while recording)
    private var focusAskedAt = 0L
    private var focusScanning = false
    private var pendingStart: Runnable? = null   // (a recording's start, after its sound)
    @Volatile private var wbB = 0f
    @Volatile private var wbQueued = false   // (the worker sets the latest, once)
    private var fps = 30
    // exposure: auto (AE, AE lock as the box says); the shutter set, ISO auto: the shutter's (its
    // ISO ours, priorityStep); both set: manual
    private var isoChoices = listOf(100)
    private var iso = 0                    // 0: auto
    private var shutter = -1               // SHUTTERS' index (0: 180 degrees); -1: auto
    private val manual get() = iso > 0 && shutter >= 0
    private val priority get() = iso == 0 && shutter >= 0
    private var tvIso = 0.0                // (the shutter's: the ISO we set; 0: auto metering first)
    private var tvLevel = 0.0              // (the frames' level auto gave them: kept to)
    private var tvSince = 0L               // (the last change, or the metering's start)
    private var tvSettled = 0L             // (metering: since when auto has been converged; 0: not)
    private var seenIso = 0                // (the camera's, lately, whatever the mode)
    private var seenNs = 0L
    private var mlv21 = false              // MLV v2.1: PCAM, PFRM blocks of their own (else 2.0, DEBG)
    private var aeCap = true               // auto's ISO kept to the analog gain's top (capAe)
    private var capHeld = false            // (auto over it: held there by us, AE off)
    private var capIso = 0
    private var capNs = 0L
    private var capRefIso = 0              // (auto's, as it went over: its ISO, exposure, the frames' level)
    private var capRefNs = 0L
    private var capRefLevel = 0.0
    private var capOver = 0                // (status ticks auto has been over it)
    private var capSince = 0L
    private var capLeftAt = 0L
    private var capMargin = 1.19           // (how far under the top auto must come back to; doubled if it goes straight back over)
    private var lastExposureNs = 0L
    private var previewSize: Size? = null
    // focus: 0 AF-C, 1 AF-S, 2 MF; the point tapped (the sensor's fractions, the view's for its box;
    // null: the whole frame); MF's distance (diopters); the lens's (Native.focusInfo)
    private var focusMode = Defaults.FOCUS
    private var focusPoint: Pair<Float, Float>? = null
    private var focusPointView: Pair<Float, Float>? = null
    private var mfDiopters = 0f
    // MF's focus marks (diopters; the lens's own, kept), the pull to one: its time, its ease in and out (%)
    private val marks = mutableListOf<Float>()
    private var pullSeconds = 2f
    private var pullIn = 30
    private var pullOut = 30
    private var pulling: android.view.Choreographer.FrameCallback? = null
    private var focusInfo = floatArrayOf(0f, 0f, 0f, 0f)
    // the magnifier: its factor (1: whole) and the point of the whole frame (view fractions) at its middle
    private var magnify = 1f
    private var magnifyX = 0.5f
    private var magnifyY = 0.5f

    private var resumed = false
    @Volatile private var cameraOpen = false
    // (each open's number: a later open, a standby or a close stops an earlier's retries)
    private val openGen = java.util.concurrent.atomic.AtomicInteger()
    @Volatile private var recording = false
    // the recordings stopped, their last frames being written (a new one may start meanwhile, the
    // memory allowing); their paths (a new one's name never one of theirs)
    private val savingCount = java.util.concurrent.atomic.AtomicInteger(0)
    private val saving get() = savingCount.get() > 0
    private val savingPaths = java.util.Collections.synchronizedSet(mutableSetOf<String>())
    private var stillsPending = 0          // (as the status last said)
    private var recWriteMBs = 0.0          // (the storage's speed as the recording writes, measured: speedStep)
    private var speedFrom = 0L             // (its window: since when, the bytes written then)
    private var speedBytes = 0.0
    private var drainMBs = 0.0             // (the saving's: its bytes left going down a second)
    private var drainFrom = 0L
    private var drainBytes = 0.0
    private var lastStillShown = ""
    private var recordPath = ""
    private var dest = Destination("phone", File("/sdcard"), false)   // where recordings and stills go (chooseDestination)
    private var recordDest: Destination? = null                       // the recording's
    private var freeBytes = -1L                                         // dest's, lately (-1: unknown)
    private var ticks = 0

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        application.registerActivityLifecycleCallbacks(appGone)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        setContentView(R.layout.main)
        Screens.show(window, recorderScreen)
        prefs = getSharedPreferences("mlvcam", Context.MODE_PRIVATE)
        preview = findViewById(R.id.preview)
        overlay = findViewById(R.id.overlay)
        hud = findViewById(R.id.hud)
        recordButton = hud.record
        codecPill = hud.codec
        soundBox = hud.sound
        lockBox = hud.lock
        lensChips = hud.lenses
        formatPill = hud.format
        fpsPill = hud.fps
        isoPill = hud.iso
        shutterPill = hud.shutter
        focusChips = hud.focusModes
        focusScale = hud.focus
        hud.meter.source = { Native.soundMeter() }

        codec = prefs.getInt("codec", 1).coerceIn(0, CODECS.size - 1)
        codecPill.items = CODECS.map { it.label }
        codecPill.setSelection(codec)
        codecPill.onSelect = onSelect@{ pos ->
            codec = pos
            prefs.edit().putInt("codec", pos).apply()
        }
        // (the file's version, its balloon after STBY: 2.0 by default, every reader's; 2.1 the
        // phone's metadata in blocks of its own; not while recording)
        mlv21 = prefs.getBoolean("mlv21", false)
        hud.mlv.isChecked = mlv21
        hud.mlv.setOnCheckedChangeListener { _, on ->
            if (on == mlv21) return@setOnCheckedChangeListener
            mlv21 = on
            prefs.edit().putBoolean("mlv21", mlv21).apply()
            hud.message(if (mlv21) "MLV 2.1: the phone's metadata in blocks of its own"
                else "MLV 2.0: the phone's metadata in debug blocks", untilTouch = true)
        }
        soundBox.isChecked = prefs.getBoolean("sound", Defaults.SOUND)
        soundBox.setOnCheckedChangeListener { _, on ->
            prefs.edit().putBoolean("sound", on).apply()
            applySound()
        }
        lensChips.onSelect = onSelect@{ pos ->
            if (pos != cameraIndex && pos < cameras.size && !recording) {
                cameraIndex = pos
                prefs.edit().putString("camera", cameras[pos].key).apply()
                loadModes()
                reconfigure()
            }
        }
        formatPill.onSelect = onSelect@{ pos ->
            val f = modes.formats.getOrNull(pos)
            if (f != null && f != format && !recording) {
                val output = f.raw != format?.raw
                stopCropEdit()
                format = f
                if (f.free) loadFree()
                prefs.edit().putString("format", f.key).apply()
                if (output) {   // another RAW16 output: the camera opened again
                    fillFps()
                    choosePreviewSize()
                    reconfigure()
                } else {
                    updateOverlay()
                }
            }
        }
        // under the format's choices: a free crop's editing; a crop's full screen (a pinch too)
        var formatActions = listOf<String>()
        formatPill.actions = { k ->
            val f = modes.formats.getOrNull(k)
            formatActions = listOfNotNull(if (f?.free == true) "Edit crop" else null,
                if (f?.cropped == true) (if (overlay.fullScreen) "Exit full screen" else "Full screen") else null)
            formatActions
        }
        formatPill.onAction = { i ->
            when (formatActions.getOrNull(i)) {
                "Edit crop" -> editCrop()
                "Full screen", "Exit full screen" -> setFullScreen(!overlay.fullScreen)
            }
        }
        fpsPill.onSelect = onSelect@{ pos ->
            val f = fpsChoices().getOrNull(pos)
            if (f != null && f != fps && !recording) {
                fps = f
                prefs.edit().putInt("fps", f).apply()
                reconfigure()
            }
        }

        // ISO and shutter: "auto" first. The shutter set, ISO auto: the shutter's (ISO followed by
        // us); ISO set too: manual, the shutter taken on from the camera's exposure as it is (nothing
        // jumps); the shutter back to auto: both, ISO back to auto: the shutter's
        iso = prefs.getInt("iso", 0)
        shutter = prefs.getInt("shutter", Defaults.SHUTTER).coerceIn(-1, SHUTTERS.size - 1)
        if (shutter < 0) iso = 0
        lockBox.isChecked = prefs.getBoolean("lock", false)
        aeCap = prefs.getBoolean("aeCap", true)
        lockBox.setOnCheckedChangeListener { _, on -> prefs.edit().putBoolean("lock", on).apply(); applyExposure() }
        // the sound: unprocessed (the default) or Google's processing, our gain; a tap on the meter:
        // its panel. (The Pixel doesn't say it has an unprocessed source, yet opens one: tried, and
        // Android's processing where it fails.)
        val unprocessedOk = true
        var soundProcessed = prefs.getBoolean("soundProcessed", false)
        var soundGain = prefs.getFloat("soundGain", 0f)
        var soundBits = prefs.getInt("soundBits", 24)
        Native.setSoundMode(soundProcessed, soundGain)
        Native.setSoundBits(soundBits)
        // the microphone: the phone's, or one plugged in (followed as they come and go)
        micExternal = prefs.getBoolean("micExternal", false)
        applyMic()
        getSystemService(AudioManager::class.java).registerAudioDeviceCallback(micWatch, ui)
        aid = prefs.getInt("aid", 0).coerceIn(0, Assist.AIDS.size - 1)
        zebraIndex = prefs.getInt("zebra", 1).coerceIn(0, Assist.ZEBRAS.size - 1)
        greyIndex = prefs.getInt("grey", 1).coerceIn(0, Assist.GREYS.size - 1)
        scopeKind = prefs.getInt("scope", 0).coerceIn(0, Assist.SCOPES.size - 1)
        gridIndex = prefs.getInt("grid", 0).coerceIn(0, Assist.GRIDS.size - 1)
        spiralWay = prefs.getInt("spiral", 0).coerceIn(0, 3)
        magnifier = prefs.getInt("magnifier", Defaults.MAGNIFIER).coerceIn(0, Assist.MAGNIFIERS.size - 1)
        peaking = prefs.getInt("peaking", 0).coerceIn(0, Assist.PEAKING.size - 1)
        peakLevel = prefs.getInt("peakLevel", 1).coerceIn(0, Assist.PEAK_LEVELS.size - 1)
        hud.onAssist = {
            hud.openAssist(AssistPanel.Choices(aid, zebraIndex, greyIndex, scopeKind, gridIndex, spiralWay, magnifier, peaking, peakLevel)) { c ->
                val m = c.magnifier
                aid = c.aid; zebraIndex = c.zebra; greyIndex = c.grey; scopeKind = c.scope; gridIndex = c.grid; spiralWay = c.spiral
                peaking = c.peaking; peakLevel = c.peakLevel
                // (another magnifier while magnified: the same part, by the other)
                if (m != magnifier) {
                    magnifier = m
                    if (magnify > 1) setMagnify(magnify, magnifyX, magnifyY)
                }
                applyAssist()
            }
        }
        // (a tap on the scope: the next one)
        hud.scope.setOnClickListener {
            scopeKind = scopeKind % (Assist.SCOPES.size - 1) + 1
            applyAssist()
        }
        applyAssist()
        hud.onMeter = {
            hud.openSound(soundProcessed, soundGain, unprocessedOk, !recording, soundBits, { p, g ->
                val modeChanged = p != soundProcessed
                soundProcessed = p
                soundGain = g
                prefs.edit().putBoolean("soundProcessed", p).putFloat("soundGain", g).apply()
                worker.execute {
                    if (!Native.setSoundMode(p, g) && modeChanged) ui.post { toast("Sound: ${Native.lastError()}") }
                }
            }) { b ->
                soundBits = b
                prefs.edit().putInt("soundBits", b).apply()
                worker.execute { Native.setSoundBits(b) }   // (gMutex: held through an open)
            }
        }
        // the lens's optical stabilization (kept by the native side for each open)
        hud.ois.isChecked = prefs.getBoolean("ois", true)
        Native.setStabilization(hud.ois.isChecked)
        hud.ois.setOnCheckedChangeListener { _, on ->
            prefs.edit().putBoolean("ois", on).apply()
            worker.execute { if (!Native.setStabilization(on)) ui.post { toast("OIS: ${Native.lastError()}") } }
        }
        // the rotation lock: the controls held as they are (the stills' and frames' angle with them),
        // and the help's and the player's screens; let go, back to how the phone is held
        if (prefs.getBoolean("turnLock", Defaults.TURN_LOCK)) {
            val t = prefs.getInt("turnLocked", Defaults.TURN_LOCKED).takeIf { it in listOf(0, 90, -90) } ?: 0
            hud.turnLock.isChecked = true
            hud.turnTo(t)
            Native.setDeviceRotation(degreesOf(t))
        }
        hud.showTurnLock()
        hud.turnLock.setOnCheckedChangeListener { _, on ->
            hud.showTurnLock()
            if (on) {
                val t = hud.currentTurn
                prefs.edit().putBoolean("turnLock", true).putInt("turnLocked", t).apply()
                Native.setDeviceRotation(degreesOf(t))
                hud.message(if (t == 0) "rotation locked: portrait" else "rotation locked: landscape")
            } else {
                prefs.edit().putBoolean("turnLock", false).apply()
                if (lastDegrees >= 0) {
                    Native.setDeviceRotation(lastDegrees)
                    if (forcedTurn == null) hud.turnFor(lastDegrees)
                }
                hud.message("rotation unlocked")
            }
        }
        // white balance: the camera's auto or presets, or a temperature (kept by the native side for each open)
        // (Manual: its panel, chosen or tapped again; "Kelvin", as it was, is Manual now)
        val wbSaved = prefs.getString("wb", "Auto").let { if (it == "Kelvin") "Manual" else it }
        wbIndex = WBS.indexOfFirst { it.label == wbSaved }.coerceAtLeast(0)
        wbBoxSize = prefs.getFloat("wbBox", MEASURE_SIZE).coerceIn(MEASURE_MIN, MEASURE_MAX)
        wbR = prefs.getFloat("wbR", 0f)
        beeps.on = prefs.getBoolean("beeps", true)
        hud.soundBeeps(beeps.on) { on -> beeps.on = on; prefs.edit().putBoolean("beeps", on).apply() }
        wbB = prefs.getFloat("wbB", 0f)
        hud.wb.items = WBS.map { it.label }
        hud.wb.setSelection(wbIndex)
        applyWb()
        hud.wb.onSelect = { pos ->
            if (pos in WBS.indices) {
                wbIndex = pos
                prefs.edit().putString("wb", WBS[pos].label).apply()
                applyWb()
                if (pos == WB_MANUAL) openWbPanel() else closeWbPanel()
            }
        }
        hud.wb.onChosenTap = { pos -> if (pos == WB_MANUAL) openWbPanel() }
        // Manual's white by its temperature and tint, or by its gains (the other pair follows)
        hud.wbPanel.onTempTint = { k, t ->
            val n = Native.wbNeutral(k.toFloat(), t.toFloat())
            if (n.size >= 3) {
                setManualWhite(n[0], n[2])
                hud.wbPanel.setGains(1 / n[0], 1 / n[2])
                hud.wbPanel.setNote(measuredText(k.toFloat(), t.toFloat(), false))
            }
        }
        hud.wbPanel.onGains = { gr, gb ->
            setManualWhite(1 / gr, 1 / gb)
            val t = Native.wbTemperature(wbR, wbB)
            if (t.size >= 2) {
                hud.wbPanel.setTempTint(t[0].roundToInt(), t[1].roundToInt())
                hud.wbPanel.setNote(measuredText(t[0], t[1], false))
            }
        }
        hud.wbPanel.done = { closeWbPanel() }
        shutterPill.items = listOf("auto") + SHUTTERS.map { it.first }
        shutterPill.onSelect = onSelect@{ pos ->
            val v = pos - 1
            if (v != shutter) setExposure(if (v < 0) 0 else iso, v)
        }
        // (under auto: its cap at the analog gain's top, on or off)
        isoPill.actions = { k -> if (k == 0) listOf(if (aeCap) "Cap ${modes.isoAnalog}: on" else "Cap ${modes.isoAnalog}: off") else emptyList() }
        isoPill.onAction = {
            aeCap = !aeCap
            prefs.edit().putBoolean("aeCap", aeCap).apply()
            if (!aeCap && capHeld) releaseCap()
        }
        isoPill.onSelect = onSelect@{ pos ->
            val v = if (pos == 0) 0 else isoChoices.getOrNull(pos - 1) ?: return@onSelect
            if (v != iso) {
                if (v == 0) setExposure(0, shutter)
                else setExposure(v, if (shutter >= 0) shutter else nearestShutter(lastExposureNs))
            }
        }

        // Focus: the mode; the bar sets MF's distance (and shows AF's); a tap on the picture focuses
        // there (AF-C: keeps to it; AF-S: once, then holds), a double tap: AF-C on the whole frame
        focusMode = prefs.getInt("focus", Defaults.FOCUS).coerceIn(0, 2)
        mfDiopters = prefs.getFloat("focusD", 0f)
        focusChips.setSelection(focusMode)
        focusChips.onSelect = onSelect@{ pos -> if (pos != focusMode) setFocusMode(pos) }
        focusScale.isEnabled = focusMode == 2
        focusScale.onChange = { p ->
            stopPull()
            if (focusMode == 2) {
                mfDiopters = barToDiopters(p)
                focusScale.valueText = focusLabel(mfDiopters)
                applyFocus(false)
            }
        }
        focusScale.onRelease = { prefs.edit().putFloat("focusD", mfDiopters).apply() }
        // MF's marks: set, cleared, the pull's settings (after the modes in its drop-down); a tap on
        // one pulls the focus to it, a long press clears it
        pullSeconds = prefs.getFloat("pullS", 2f)
        pullIn = prefs.getInt("pullIn", 30)
        pullOut = prefs.getInt("pullOut", 30)
        focusChips.actions = { k -> if (k == 2 && focusInfo[0] > 0) listOf("Set mark", "Clear", "Speed") else emptyList() }
        focusChips.onAction = { i ->
            when (i) {
                0 -> setMark()
                1 -> { stopPull(); marks.clear(); saveMarks(); hud.message("marks cleared") }
                2 -> hud.openPull(pullSeconds, pullIn, pullOut) { t, a, b ->
                    pullSeconds = t; pullIn = a; pullOut = b
                    prefs.edit().putFloat("pullS", t).putInt("pullIn", a).putInt("pullOut", b).apply()
                }
            }
        }
        focusScale.onMark = { i -> marks.getOrNull(i)?.let { pullTo(it, i) } }
        focusScale.onMarkHeld = { i ->
            if (i in marks.indices) {
                stopPull()
                marks.removeAt(i)
                saveMarks()
                hud.message("mark cleared")
            }
        }
        val gestures = GestureDetector(this, object : GestureDetector.SimpleOnGestureListener() {
            override fun onDown(e: MotionEvent) = true
            override fun onSingleTapUp(e: MotionEvent): Boolean {
                val p = overlay.toPicture(e.x, e.y) ?: return false   // (off the picture: nothing)
                if (wbOpen) {   // (Manual WB's panel: the box there, measured)
                    val (sx, sy) = overlay.toSensor(p.first, p.second, modes.sensorOrientation, modes.front)
                    wbBoxX = sx.coerceIn(0f, 1f)
                    wbBoxY = sy.coerceIn(0f, 1f)
                    overlay.setMeasureBox(wbBoxSize, wbBoxX, wbBoxY)
                    measureWb()
                    return true
                }
                val (x, y) = unmagnified(p.first, p.second)
                focusAt(x, y)
                return true
            }
            override fun onLongPress(e: MotionEvent) {
                if (wbOpen) return
                val p = overlay.toPicture(e.x, e.y) ?: return
                val (x, y) = unmagnified(p.first, p.second)
                setMagnify(if (magnify > 1) 1f else 4f, x, y)
            }
            override fun onDoubleTap(e: MotionEvent): Boolean {
                if (wbOpen) return true
                focusWhole()
                return true
            }
        })
        // (a pinch: full screen in, out of it; Manual WB's panel open: its box's size, measured
        // after; while a free crop is edited, the touches are its)
        var pinch = 1f
        var pinchBox = wbBoxSize
        val pinches = ScaleGestureDetector(this, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScaleBegin(d: ScaleGestureDetector): Boolean { pinch = 1f; pinchBox = wbBoxSize; return true }
            override fun onScaleEnd(d: ScaleGestureDetector) {
                if (!wbOpen) return
                prefs.edit().putFloat("wbBox", wbBoxSize).apply()
                measureWb()
            }
            override fun onScale(d: ScaleGestureDetector): Boolean {
                pinch *= d.scaleFactor
                if (wbOpen) {
                    wbBoxSize = (pinchBox * pinch).coerceIn(MEASURE_MIN, MEASURE_MAX)
                    overlay.setMeasureBox(wbBoxSize, wbBoxX, wbBoxY)
                    return true
                }
                if (pinch > 1.25f && !overlay.fullScreen) setFullScreen(true)
                if (pinch < 0.8f && overlay.fullScreen) setFullScreen(false)
                return true
            }
        })
        overlay.setOnTouchListener { _, e ->
            if (overlay.editing) overlay.editTouch(e)
            else {
                pinches.onTouchEvent(e)
                if (!pinches.isInProgress) gestures.onTouchEvent(e)
                true
            }
        }
        overlay.fullScreen = prefs.getBoolean("fullScreen", false)
        overlay.onViewport = { preview.setViewport(it) }
        hud.cropBar.onRatio = { r ->
            freeRatio = r
            prefs.edit().putFloat("freeRatio", r).apply()
            overlay.setRatio(r)
        }
        hud.cropBar.onCentre = { overlay.centreEdit() }
        hud.cropBar.done = { stopCropEdit() }
        overlay.onEdit = { r, done ->
            val raw = size
            freeCrop = intArrayOf(r.width(), r.height(), r.left - (raw.width - r.width()) / 2, r.top - (raw.height - r.height()) / 2)
            showCropInfo()
            if (done) saveFree()
        }

        // (the camera opens once the preview's texture is made; a new picture's shape shown: the
        // recorded frame's marks shaped as it, with it)
        preview.onReady = { openIfReady() }
        preview.onShape = { w, h ->
            overlay.setShape(w, h)
            updateOverlay()
        }
        recordButton.setOnClickListener { toggleRecording() }
        hud.still.setOnClickListener { takeStill() }
        hud.files.setOnClickListener {
            if (recording || saving) toast("Recording…") else openFiles()
        }
        // (the browser: a tap plays one; Back closes it)
        hud.filesPanel.onPlay = { item, filter -> startActivity(Library.playIntent(this, item, filter)) }
        // the help (Info's link): the camera idle meanwhile, as for the browser; not while recording
        // (leaving the camera's screen would stop it)
        // Exit: not while recording (a stray tap won't end a take); what's still saving finished
        // first; then the camera, the microphone and the files closed as ever, the app out of the
        // recent ones and its process ended (nothing kept in memory)
        hud.onExit = {
            when {
                recording -> hud.message("stop recording first")
                exiting -> { exiting = false; hud.showExiting(false); hud.message("exit: cancelled") }
                else -> { exiting = true; hud.showExiting(true); exitWhenSaved(true) }
            }
        }
        hud.onHelp = {
            if (recording) hud.message("not while recording")
            else {
                standbyCamera()
                startActivity(Intent(this, HelpActivity::class.java))
            }
        }
        hud.onFilesClosed = {
            filesBack?.let { if (Build.VERSION.SDK_INT >= 33) onBackInvokedDispatcher.unregisterOnBackInvokedCallback(it as android.window.OnBackInvokedCallback) }
            filesBack = null
            Screens.show(window, recorderScreen)
            openIfReady()   // (the camera back: off while browsing)
        }
        orientation = object : OrientationEventListener(this) {
            override fun onOrientationChanged(degrees: Int) {
                if (degrees == ORIENTATION_UNKNOWN) return
                lastDegrees = degrees
                if (hud.turnLock.isChecked) return   // (locked: the controls and the files' angle held)
                Native.setDeviceRotation(degrees)
                if (forcedTurn == null) hud.turnFor(degrees)   // (the controls upright as the phone is held)
            }
        }
        hideSystemBars()   // (before the first frame: not shown at the start)
        // the whole screen: the system bars hidden (a swipe from an edge shows them a while), the
        // window over the cutout; the controls clear of the cutout alone (the layer takes it, as turned)
        window.attributes = window.attributes.apply {
            layoutInDisplayCutoutMode = if (Build.VERSION.SDK_INT >= 30) android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
                else android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES
        }
        findViewById<View>(R.id.root).setOnApplyWindowInsetsListener { _, insets ->
            val c = insets.displayCutout
            hud.setInsets(c?.safeInsetLeft ?: 0, c?.safeInsetTop ?: 0, c?.safeInsetRight ?: 0, c?.safeInsetBottom ?: 0)
            // the camera's hole itself (its outline where the phone gives it; else its padded box):
            // how far it reaches in from its edge
            val root = findViewById<View>(R.id.root)
            val hole = IntArray(4)
            val path = if (Build.VERSION.SDK_INT >= 31) c?.cutoutPath else null
            val boxes = if (path != null) listOf(android.graphics.RectF().also { path.computeBounds(it, true) })
                else c?.boundingRects?.map { android.graphics.RectF(it) } ?: emptyList()
            hud.setHoleBox(boxes.filter { !it.isEmpty }.map { android.graphics.Rect(it.left.toInt(), it.top.toInt(), kotlin.math.ceil(it.right).toInt(), kotlin.math.ceil(it.bottom).toInt()) })
            for (b in boxes) {
                if (b.isEmpty) continue
                val w = root.width.toFloat().takeIf { it > 0 } ?: resources.displayMetrics.widthPixels.toFloat()
                val h = root.height.toFloat().takeIf { it > 0 } ?: resources.displayMetrics.heightPixels.toFloat()
                val near = listOf(b.left, b.top, w - b.right, h - b.bottom)
                val edge = near.indices.minBy { near[it] }
                val depth = when (edge) { 0 -> b.right; 1 -> b.bottom; 2 -> w - b.left; else -> h - b.top }
                hole[edge] = maxOf(hole[edge], depth.toInt())
            }
            hud.setHole(hole)
            // (the system's bars back for good, not a swipe's moment: e.g. after another app's
            // window, the shade: hidden again at once; the camera and microphone's green
            // indicator is the system's own, no app hides it: the controls take no notice of it)
            if (Build.VERSION.SDK_INT >= 30 && insets.isVisible(WindowInsets.Type.systemBars())) ui.post { hideSystemBars() }
            insets
        }
        // (debug: the layer turned as given, for screenshots: am start ... --ei turn 90)
        forcedTurn = intent.getIntExtra("turn", 1).takeIf { (applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0 && it in listOf(0, 90, -90) }
        forcedTurn?.let { hud.turnTo(it) }
        cameras = findCameras(getSystemService(Context.CAMERA_SERVICE) as CameraManager)
        Log.i(TAG, "cameras: " + cameras.joinToString { "${it.label} (${it.key})" })
        if (cameras.isEmpty()) {
            hud.setStatus(listOf(Seg("No camera with RAW output on this phone.")), emptyList(), "")
            return
        }
        // (debug: a camera of the list, for tests: am start ... --es camera 0/5; not kept)
        val saved = intent.getStringExtra("camera")?.takeIf { (applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0 }
            ?: prefs.getString("camera", null)
        cameraIndex = cameras.indexOfFirst { it.key == saved }.takeIf { it >= 0 }
            ?: cameras.indexOfFirst { it.label.startsWith("1×") }.coerceAtLeast(0)
        lensChips.items = cameras.map { it.label }
        lensChips.setSelection(cameraIndex)
        loadModes()
        applyExposure()
    }

    private fun hideSystemBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            @Suppress("DEPRECATION") window.setDecorFitsSystemWindows(false)
            window.insetsController?.let {
                it.hide(WindowInsets.Type.systemBars())
                it.systemBarsBehavior = android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
        } else {
            @Suppress("DEPRECATION")
            window.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY or View.SYSTEM_UI_FLAG_FULLSCREEN or
                View.SYSTEM_UI_FLAG_HIDE_NAVIGATION or View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION or
                View.SYSTEM_UI_FLAG_LAYOUT_STABLE
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    // (debug: the layer turned as given on a running app too, for tests of a turn: am start -f
    // 0x20000000 ... --ei turn 0)
    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        val turn = intent.getIntExtra("turn", 1).takeIf { (applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE) != 0 && it in listOf(0, 90, -90) }
        if (turn != null) {
            forcedTurn = turn
            hud.turnTo(turn)
        }
    }

    override fun onResume() {
        super.onResume()
        resumed = true
        hideSystemBars()
        if (hud.filesOpen) hud.filesPanel.refresh()   // (back from the player: as it is now)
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
        // (the debug turn, for my screenshots: for this time only; back, the phone's own)
        if (forcedTurn != null) { forcedTurn = null; intent.removeExtra("turn") }
        ui.removeCallbacks(statusTick)
        stopPull()
        // (to the player, from the browser: kept idle, see standbyCamera; closed as the app goes)
        if (!standby) closeCamera()
        super.onPause()
    }

    override fun onDestroy() {
        application.unregisterActivityLifecycleCallbacks(appGone)
        getSystemService(AudioManager::class.java).unregisterAudioDeviceCallback(micWatch)
        closeCamera()   // (an idle one too)
        hud.filesPanel.release()
        beeps.release()
        worker.shutdown()
        preview.release()
        super.onDestroy()
        // (Exit: once the worker has closed the camera, the files and the microphone, the process
        // ended: nothing of the app left in memory)
        if (exitingNow) Thread {
            runCatching { worker.awaitTermination(5, TimeUnit.SECONDS) }
            android.os.Process.killProcess(android.os.Process.myPid())
        }.start()
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, results: IntArray) {
        if (requestCode == 2) {   // the microphone
            if (results.isNotEmpty() && results[0] == PackageManager.PERMISSION_GRANTED) applySound()
            else soundBox.isChecked = false
            return
        }
        if (results.isNotEmpty() && results[0] == PackageManager.PERMISSION_GRANTED) openIfReady()
        else hud.setStatus(listOf(Seg("MLVCam needs the camera.")), emptyList(), "")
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


    // --- the camera and its modes ---

    // The chosen camera's formats and frame rates; the saved choices where it has them
    private fun loadModes() {
        val cam = cameras.getOrNull(cameraIndex) ?: return
        modes = CameraModes.of(getSystemService(Context.CAMERA_SERVICE) as CameraManager, cam)
        hud.ois.isEnabled = modes.ois   // (a lens without it: its balloon says "no OIS")
        val saved = prefs.getString("format", "")
        format = modes.formats.firstOrNull { it.key == saved } ?: modes.formats.firstOrNull()
        stopCropEdit()
        if (format?.free == true) loadFree()
        formatPill.items = modes.formats.map { it.label }
        formatPill.setSelection(modes.formats.indexOf(format).coerceAtLeast(0))
        Log.i(TAG, "${cam.label}: " + modes.formats.joinToString { "${it.label} ≤${it.raw.maxFps}" })
        fillFps()
        fillIso()
        choosePreviewSize()
    }

    // The frame rates the camera holds steady (fixed AE ranges) up to the output's fastest
    // (manual exposure sets the frame duration itself: any of the usual rates)
    private fun fpsChoices(): List<Int> {
        val all = if (manual && modes.manual) (modes.fixedFps + listOf(24, 25, 30, 48, 50, 60)).distinct().sorted() else modes.fixedFps
        return all.filter { it <= size.maxFps }.ifEmpty { listOf(size.maxFps) }
    }

    private fun fillFps() {
        val choices = fpsChoices()
        val saved = prefs.getInt("fps", Defaults.FPS)
        fps = choices.lastOrNull { it <= saved } ?: choices.first()
        fpsPill.items = choices.map { "$it" }
        fpsPill.setSelection(choices.indexOf(fps))
    }

    // ISO in third stops within the camera's range, its base and the analog gain's top among them
    // (in place of a third stop within a sixth of a stop of them); marked so, and the digital ones
    private fun fillIso() {
        if (capHeld) releaseCap()   // (another lens: its own top)
        val limits = listOf(modes.isoMin, modes.isoAnalog)
        isoChoices = (ISOS.filter { v -> v in modes.isoMin..modes.isoMax && limits.none { abs(ln(v.toDouble() / it)) < ln(2.0) / 6 } } + limits)
            .distinct().sorted()
        if (iso > 0) iso = isoChoices.minByOrNull { abs(ln(it.toDouble() / iso)) }!!
        isoPill.items = listOf("auto") + isoChoices.map { isoLabel(it) }
        showExposure()
    }

    private fun isoLabel(v: Int) = when {
        v == modes.isoMin -> "$v base"
        v == modes.isoAnalog -> "$v analog max"
        v > modes.isoAnalog -> "$v digital"
        v == modes.isoInvariant -> "$v invariant"
        v in modes.isoClean -> "$v clean"
        else -> "$v"
    }

    // Auto's ISO kept to the analog gain's top: over it (half a second), AE off and the exposure
    // held by us at the top, as long as auto's own allows up to the frame; the frames' level then
    // says the light: back to auto as it would come under the top again (by a margin, doubled when
    // it goes straight back over). The camera's own AE knows no top; its compensation doesn't
    // hold it in the dark (the Pixel at 60 fps: ISO 1410 at -4 EV).
    private fun capAe(s: Status) {
        if (!aeCap || manual || priority || !s.open) { if (capHeld) releaseCap(); return }
        val now = SystemClock.uptimeMillis()
        if (!capHeld) {
            if (lockBox.isChecked || s.exposureNs <= 0 || s.iso <= modes.isoAnalog * 1.02) { capOver = 0; return }
            if (++capOver < 2) return
            capRefIso = s.iso
            capRefNs = s.exposureNs
            capRefLevel = s.level
            capIso = modes.isoAnalog
            // (auto's own may run a little past the frame in the dark: never less than it)
            capNs = (capRefNs.toDouble() * capRefIso / capIso).toLong().coerceIn(capRefNs, maxOf(capRefNs, (1e9 / fps).toLong()))
            capMargin = if (now - capLeftAt < 3000) (capMargin * 2).coerceAtMost(8.0) else 1.19
            capHeld = true
            capSince = now
            applyExposure()
            return
        }
        if (lockBox.isChecked || now - capSince < 1000 || s.level <= 0) return
        // (the light against when it went over, by the frames' level a unit of ISO and time; the
        // ISO auto would take for it at our exposure)
        val light = (s.level / (capIso.toDouble() * capNs)) / (maxOf(capRefLevel, 0.002) / (capRefIso.toDouble() * capRefNs))
        val wanted = capRefIso * capRefNs / (light * capNs)
        if (wanted < capIso / capMargin) releaseCap()
    }

    private fun releaseCap() {
        capHeld = false
        capOver = 0
        capLeftAt = SystemClock.uptimeMillis()
        applyExposure()
    }

    // The shutter's exposure: ISO ours, the frames kept at the level the camera's auto gave them.
    // First auto (a second: metered), its ISO and exposure then made the shutter's; then, a few
    // times a second, the ISO followed where the level's off by more than a sixth of a stop (most of
    // the way at once, at most 2 stops: the frames come a few later), within the camera's range (to
    // the analog gain's top with the cap on); held while AE-L is
    private fun priorityStep(s: Status) {
        if (!priority || !s.open) return
        val now = SystemClock.uptimeMillis()
        val ns = shutterNs()
        val top = (if (aeCap) modes.isoAnalog else modes.isoMax).toDouble()
        val lo = modes.isoMin.toDouble()
        if (tvIso <= 0) {
            // (auto's level once it has settled: converged a while, its level then the frames'; 4 s at
            // most. Not a black picture's (the lens covered, the phone face down: auto "converged" at
            // its top, ~0.0001): auto kept until there's something to see, else every scene after
            // would be held that dark)
            if (tvSince == 0L || (s.level in 0.0..0.001 && s.iso > 0)) {   // (black: the wait starts as light comes)
                tvSince = now
                tvSettled = 0L
                return
            }
            val settled = s.aeState == 2 || s.aeState == 3 || s.aeState == 4
            if (!settled) tvSettled = 0L else if (tvSettled == 0L) tvSettled = now
            val ready = (tvSettled > 0 && now - tvSettled >= 400 && now - tvSince >= 700) || now - tvSince >= 4000
            if (!ready || s.iso <= 0 || s.exposureNs <= 0 || s.level < 0.001) return
            tvLevel = s.level.coerceIn(0.01, 0.3)
            tvIso = (s.iso.toDouble() * s.exposureNs / ns).coerceIn(lo, maxOf(lo, top))
            Log.i(TAG, "shutter: metered level %.4f (auto: ISO %d, %.2f ms, AE state %d, after %d ms): ISO %.0f".format(
                s.level, s.iso, s.exposureNs / 1e6, s.aeState, now - tvSince, tvIso))
            tvSince = now
            applyExposure()
            return
        }
        if (lockBox.isChecked || now - tvSince < 500 || s.level <= 0) return
        val off = ln(tvLevel / s.level)
        if (abs(off) < ln(2.0) / 6) return
        val next = (tvIso * exp((off * 0.8).coerceIn(-2 * ln(2.0), 2 * ln(2.0)))).coerceIn(lo, maxOf(lo, top))
        if (abs(ln(next / tvIso)) < 0.02) return
        tvIso = next
        tvSince = now
        applyExposure()
    }

    // The shutter's exposure metered again (auto a moment, priorityStep then takes its level)
    private fun remeter() {
        tvIso = 0.0
        tvLevel = 0.0
        tvSince = 0L
        tvSettled = 0L
        if (priority) applyExposure()
    }

    // The shutter's exposure time (180°: half the frame's)
    private fun shutterNs(): Long = SHUTTERS.getOrNull(shutter)?.second?.takeIf { it > 0 } ?: (1e9 / fps / 2).toLong()

    private fun nearestShutter(ns: Long): Int {
        if (ns <= 0) return 0
        val frame = 1e9 / fps
        return SHUTTERS.indices.minByOrNull { k ->
            val t = SHUTTERS[k].second.takeIf { it > 0 }?.toDouble() ?: (frame / 2)
            abs(ln(t / ns))
        } ?: 0
    }

    // Exposure as given (iso 0, shutter -1: auto): kept, shown, the camera's; manual's frame rates
    private fun setExposure(isoValue: Int, shutterIndex: Int) {
        iso = isoValue
        shutter = shutterIndex
        // (the shutter's: metered by auto once; after, taken on from the exposure as it is)
        tvIso = if (priority && tvLevel > 0 && seenIso > 0 && seenNs > 0)
            (seenIso.toDouble() * seenNs / shutterNs()).coerceIn(modes.isoMin.toDouble(), maxOf(modes.isoMin, if (aeCap) modes.isoAnalog else modes.isoMax).toDouble())
            else 0.0
        tvSince = 0L
        prefs.edit().putInt("iso", iso).putInt("shutter", shutter).apply()
        showExposure()
        applyExposure()
        val before = fps
        fillFps()   // (manual: rates the AE ranges don't have)
        if (fps != before) reconfigure()
    }

    private fun showExposure() {
        isoPill.setSelection(if (iso > 0) isoChoices.indexOf(iso) + 1 else 0)
        shutterPill.setSelection(shutter + 1)
        lockBox.isEnabled = !manual && !recording
    }

    private fun applyExposure() {
        val ours = priority && tvIso > 0   // (the shutter's, metered: ISO ours, AE off)
        val mode = if (manual || ours) 2 else if (lockBox.isChecked) 1 else 0
        val ns = if (shutter >= 0) SHUTTERS[shutter].second else 0L
        val isoValue = if (ours) tvIso.roundToInt() else iso
        // (auto held at the analog top: ours, AE off, as locked or not)
        val held = capHeld && aeCap && !manual
        val m = if (held) 2 else mode
        val isoSet = if (held) capIso else isoValue
        val nsSet = if (held) capNs else ns
        worker.execute {
            if (!Native.setExposure(m, isoSet, nsSet)) {
                val e = Native.lastError()
                ui.post { toast("Exposure: $e") }
            }
        }
    }

    // The preview: the largest size of the raw frame's aspect up to 1920 x 1080
    private fun choosePreviewSize() {
        val cam = cameras.getOrNull(cameraIndex) ?: return
        val cm = getSystemService(Context.CAMERA_SERVICE) as CameraManager
        // (a lens's own sizes: its preview stream is its own)
        val map = cm.getCameraCharacteristics(cam.physicalId.ifEmpty { cam.id }).get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
            ?: cm.getCameraCharacteristics(cam.id).get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP) ?: return
        val aspect = if (size.height > 0) size.width.toDouble() / size.height else 4.0 / 3
        val sizes = map.getOutputSizes(android.graphics.SurfaceTexture::class.java) ?: return
        val fit = sizes.filter { it.width <= 1920 && it.height <= 1080 }
        // (the output's shape, else the nearest: the camera crops the preview to its shape from the
        // sensor's, the overlay maps the marks through that)
        val shape = { s: Size -> (s.width.toDouble() / s.height - aspect).let { d -> (abs(d) / 0.02).toInt() } }
        val chosen = fit.minWithOrNull(compareBy<Size> { shape(it) }.thenByDescending { it.width * it.height }) ?: sizes.last()
        previewSize = chosen   // (the stream's size: given to the preview's texture as the session is made)
    }

    private fun openIfReady() {
        val surface = preview.cameraSurface
        val ps = previewSize
        // (not with the browser open: the camera's idle while browsing, and so through the player
        // and back; see standbyCamera)
        if (!resumed || surface == null || ps == null || cameraOpen || cameras.isEmpty() || hud.filesOpen) return
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) return
        val cam = cameras[cameraIndex]
        val (w, h, f) = Triple(size.width, size.height, fps)
        cameraOpen = true
        standby = false   // (the same camera: its device taken up again)
        val gen = openGen.incrementAndGet()
        // the shutter's level metered again by auto (a new scene, maybe: the last one's kept no more)
        remeter()
        // (the preview keeps its last frame until the new session's first, then takes its shape)
        preview.beginSwitch()
        worker.execute {
            if (!cameraOpen || openGen.get() != gen) return@execute   // (closed meanwhile: the preview maybe released)
            preview.setBufferSize(ps.width, ps.height)
            // a camera just let go of (another app, our last process) can be busy for a moment
            var e = ""
            for (attempt in 0 until 5) {
                if (!cameraOpen || openGen.get() != gen) return@execute
                if (Native.open(cam.id, cam.physicalId, Build.MANUFACTURER, Build.MODEL, f, w, h, surface)) {
                    preview.endSwitch(ps.width, ps.height, Native.sessionStart())
                    val fi = Native.focusInfo()
                    ui.post { focusOpened(fi) }   // (the marks: with the new session's first frame, onShape)
                    return@execute
                }
                e = Native.lastError()
                Log.w(TAG, "open: $e")
                Thread.sleep(400)
            }
            ui.post {   // (unless another open or a close came meanwhile: that one's state kept)
                if (openGen.get() != gen) return@post
                cameraOpen = false
                toast("Camera: $e")
            }
        }
    }

    // The camera idle while browsing (and in the player, and back): no RAW frames, the device kept
    // open with a small stream, the microphone kept. To Android both are still in use: no new
    // privacy event as it resumes, so no chip
    // and none of the status bar Android forces over the app with it (SystemUI shows them as a
    // camera or microphone starts, unless the same came back within 3 s). Closed for good as the
    // app goes to the background (appGone) or closes the camera otherwise.
    private var standby = false
    private var started = 0   // (the app's activities on screen: none, it's gone to the background)

    private val appGone = object : android.app.Application.ActivityLifecycleCallbacks {
        override fun onActivityStarted(a: android.app.Activity) { started++ }
        override fun onActivityStopped(a: android.app.Activity) {
            if (--started <= 0) { started = 0; if (standby) closeCamera() }
        }
        override fun onActivityCreated(a: android.app.Activity, b: Bundle?) {}
        override fun onActivityResumed(a: android.app.Activity) {}
        override fun onActivityPaused(a: android.app.Activity) {}
        override fun onActivitySaveInstanceState(a: android.app.Activity, b: Bundle) {}
        override fun onActivityDestroyed(a: android.app.Activity) {}
    }

    // The phone's angle (OrientationEventListener's) a turn of the controls is for: turnFor's inverse
    private fun degreesOf(turn: Int) = when (turn) { -90 -> 90; 90 -> 270; else -> 0 }

    private fun standbyCamera() {
        if (!cameraOpen || recording || saving) return
        cameraOpen = false
        openGen.incrementAndGet()
        standby = true
        worker.execute { Native.standby() }
    }

    private fun closeCamera() {
        if (!cameraOpen && !standby) return
        standby = false
        cameraOpen = false
        openGen.incrementAndGet()
        val starting = pendingStart?.also { ui.removeCallbacks(it); pendingStart = null } != null
        val wasRecording = recording && !starting   // (one not begun yet, in its sound: nothing to stop)
        recording = false
        recordButton.isActivated = false
        if (wasRecording) savingCount.incrementAndGet()
        worker.execute {   // (the recording stopped first, then the camera: in order)
            if (wasRecording) {
                Native.stopRecording()
                savingCount.decrementAndGet()
            }
            Native.close()
        }
    }

    // Another lens, size or rate: the camera opened again without closing it (the native side keeps
    // the device and the microphone when it's the same camera: no status bar from Android)
    private fun reconfigure() {
        if (recording) return
        cameraOpen = false
        openIfReady()   // (now, or when the preview's new size has taken)
    }

    // --- focus ---

    // A lens just opened: its focus controls (none: fixed focus), no point, not magnified
    private fun focusOpened(info: FloatArray) {
        focusInfo = info
        stopPull()
        magnify = 1f
        magnifyTurn++
        // (the preview whole too: the camera is; its magnifier's window was the old lens's)
        preview.setMagnify(1f, 0.5f, 0.5f, Assist.GREY_AT[greyIndex])
        overlay.cropHidden = false
        hud.focusShown = info[0] > 0
        focusScale.ticks = focusTicks()
        focusPoint = null
        focusPointView = null
        overlay.showFocus(-1f, -1f)
        loadMarks()
        if (info[0] <= 0) return
        mfDiopters = mfDiopters.coerceIn(0f, info[1])
        if (focusMode == 2) {
            focusScale.progress = dioptersToBar(mfDiopters)
            focusScale.valueText = focusLabel(mfDiopters)
        }
        applyFocus(false)
    }

    // AF-C, AF-S (focusing now), MF (from where the lens is)
    private fun setFocusMode(mode: Int) {
        if (mode == 2 && focusMode != 2) {
            val s = Status(Native.status())
            if (s.open) mfDiopters = s.focusDiopters.coerceIn(0f, focusInfo[1])
            prefs.edit().putFloat("focusD", mfDiopters).apply()
            focusPoint = null
            focusPointView = null
        }
        if (mode != 2) stopPull()
        focusMode = mode
        prefs.edit().putInt("focus", mode).apply()
        if (mode == 1) askFocus()
        if (focusChips.selection != mode) focusChips.setSelection(mode)
        focusScale.isEnabled = mode == 2
        if (mode == 2) {
            focusScale.progress = dioptersToBar(mfDiopters)
            focusScale.valueText = focusLabel(mfDiopters)
            focusScale.valueColor = 0xFFFFFFFF.toInt()
        }
        applyFocus(mode == 1)
    }

    // --- MF's marks and the pull ---

    private fun marksKey() = cameras.getOrNull(cameraIndex)?.let { "marks ${it.id}/${it.physicalId}" }

    private fun loadMarks() {
        marks.clear()
        val key = marksKey()
        if (key != null && focusInfo[0] > 0)
            prefs.getString(key, "")!!.split(',').mapNotNullTo(marks) { it.toFloatOrNull()?.coerceIn(0f, focusInfo[1]) }
        showMarks()
    }

    private fun saveMarks() {
        marksKey()?.let { prefs.edit().putString(it, marks.joinToString(",")).apply() }
        showMarks()
    }

    // (along the bar, the closest focus first)
    private fun showMarks() {
        marks.sortByDescending { it }
        focusScale.marks = if (focusInfo[0] > 0) marks.map { dioptersToBar(it) } else emptyList()
    }

    private fun setMark() {
        if (focusInfo[0] <= 0 || focusMode != 2) return
        val at = dioptersToBar(mfDiopters)
        if (marks.any { kotlin.math.abs(dioptersToBar(it) - at) < 6 }) return hud.message("marked already")
        marks.add(mfDiopters)
        saveMarks()
        hud.message("mark set: ${focusScale.valueText}")
    }

    // From where the lens is to the mark, along the bar, in the pull's time: speeding up for its
    // ease in's share of it, slowing down for its ease out's (in between, at an even speed)
    private fun pullTo(d: Float, index: Int) {
        if (focusInfo[0] <= 0 || focusMode != 2) return
        stopPull()
        val max = focusInfo[1]
        fun bar(x: Float) = 1 - sqrt((x / max).coerceIn(0f, 1f))   // (0 .. 1: the closest .. infinity)
        val from = bar(mfDiopters)
        val to = bar(d)
        var a = pullIn / 100f
        var b = pullOut / 100f
        if (a + b > 1) { val k = a + b; a /= k; b /= k }
        val peak = 1 / (1 - a / 2 - b / 2)
        val ease = android.animation.TimeInterpolator { t ->
            when {
                t < a -> peak * t * t / (2 * a)
                t > 1 - b -> 1 - peak * (1 - t) * (1 - t) / (2 * b)
                else -> peak * (a / 2 + (t - a))
            }
        }
        focusScale.target = index
        // (timed by the display's frames themselves: not the animators', which the system's
        // animation scale speeds up, or skips)
        val length = (pullSeconds * 1e9).toLong()
        var start = -1L
        val frame = object : android.view.Choreographer.FrameCallback {
            override fun doFrame(now: Long) {
                if (pulling !== this) return
                if (start < 0) start = now
                val t = ((now - start).toFloat() / length).coerceIn(0f, 1f)
                val u = from + (to - from) * ease.getInterpolation(t)
                mfDiopters = max * (1 - u) * (1 - u)
                focusScale.progress = (u * 1000).roundToInt()
                focusScale.valueText = focusLabel(mfDiopters)
                applyFocus(false)
                if (t < 1) android.view.Choreographer.getInstance().postFrameCallback(this)
                else {
                    pulling = null
                    focusScale.target = -1
                    prefs.edit().putFloat("focusD", mfDiopters).apply()
                }
            }
        }
        pulling = frame
        android.view.Choreographer.getInstance().postFrameCallback(frame)
    }

    private fun stopPull() {
        val p = pulling ?: return
        pulling = null
        android.view.Choreographer.getInstance().removeFrameCallback(p)
        focusScale.target = -1
        prefs.edit().putFloat("focusD", mfDiopters).apply()
    }

    // Focus and the magnifier go to the camera on the worker (never waiting here for a camera call
    // in progress: a lens opening, a recording starting), the latest asked only: one still waiting
    // is taken over (an MF drag's many steps, one call)
    private class FocusAsk(val mode: Int, val diopters: Float, val x: Float, val y: Float, val trigger: Boolean)
    private val focusAsk = AtomicReference<FocusAsk?>(null)
    private class MagnifyAsk(val factor: Float, val x: Float, val y: Float, val sx: Float, val sy: Float, val raw: Boolean, val turn: Int,
                             val focusScale: Float)
    private val magnifyAsk = AtomicReference<MagnifyAsk?>(null)
    @Volatile private var magnifyTurn = 0   // (a camera closed: a magnifier asked before it not applied)

    private fun applyFocus(trigger: Boolean) {
        val (x, y) = focusPoint ?: (-1f to -1f)
        val mode = focusMode
        val d = mfDiopters
        // (a trigger waiting kept: AF-S's focusing not lost to a later step)
        if (focusAsk.getAndUpdate { w -> FocusAsk(mode, d, x, y, trigger || w?.trigger == true) } == null) worker.execute {
            val a = focusAsk.getAndSet(null) ?: return@execute
            if (!Native.setFocus(a.mode, a.diopters, a.x, a.y, a.trigger)) Log.w(TAG, "focus: ${Native.lastError()}")
        }
        showFocusBox()
    }

    // The magnifier: `factor` times (1: whole) about a point of the whole frame (view fractions);
    // shown once the camera has taken it (magnified)
    private fun setMagnify(factor: Float, x: Float, y: Float) {
        if (!cameraOpen) return
        val (sx, sy) = overlay.toSensor(x, y, modes.sensorOrientation, modes.front)
        val ask = MagnifyAsk(factor, x, y, sx, sy, magnifier == 0, magnifyTurn, overlay.boxScale())
        if (magnifyAsk.getAndSet(ask) == null) worker.execute {
            val a = magnifyAsk.getAndSet(null) ?: return@execute
            if (a.turn != magnifyTurn) return@execute
            val f = Native.setMagnify(a.factor, a.sx, a.sy, a.raw, a.focusScale)
            val e = if (f <= 0) Native.lastError() else ""
            ui.post { magnified(a, f, e) }
        }
    }

    // (the camera's answer: the factor it took, 0 failed)
    private fun magnified(a: MagnifyAsk, f: Float, e: String) {
        if (a.turn != magnifyTurn || !cameraOpen) return
        if (f <= 0) return toast("Magnify: $e")
        val x = a.x
        val y = a.y
        val raw = a.raw
        magnify = f
        val half = 0.5f / f   // (the middle kept so the magnified part stays in the frame, as the camera does)
        magnifyX = x.coerceIn(half, 1 - half)
        magnifyY = y.coerceIn(half, 1 - half)
        // (Android's: the camera's stream zoomed, drawn as it comes; the RAW's: ours)
        preview.setMagnify(if (raw) f else 1f, magnifyX, magnifyY, Assist.GREY_AT[greyIndex])
        overlay.cropHidden = f > 1
        showFocusBox()
    }

    // A point of the view (fractions) as a point of the whole frame, the magnifier undone
    private fun unmagnified(vx: Float, vy: Float): Pair<Float, Float> =
        if (magnify <= 1) vx to vy else (magnifyX + (vx - 0.5f) / magnify) to (magnifyY + (vy - 0.5f) / magnify)

    private fun showFocusBox(color: Int = 0xFFFFFFFF.toInt()) {
        val p = focusPointView ?: return overlay.showFocus(-1f, -1f)
        if (wbOpen) return overlay.showFocus(-1f, -1f)   // (Manual WB's box alone meanwhile)
        val x = (p.first - magnifyX) * magnify + 0.5f
        val y = (p.second - magnifyY) * magnify + 0.5f
        if (magnify > 1 && (x !in 0f..1f || y !in 0f..1f)) return overlay.showFocus(-1f, -1f)   // (off the part shown)
        overlay.showFocus(if (magnify > 1) x else p.first, if (magnify > 1) y else p.second, color)
    }

    // A tap on the picture (view fractions): AF-C keeps to the point, AF-S focuses on it once
    private fun focusAt(vx: Float, vy: Float) {
        if (!cameraOpen || focusInfo[0] <= 0 || focusMode == 2) return
        focusPointView = vx to vy
        focusPoint = overlay.toSensor(vx, vy, modes.sensorOrientation, modes.front)
        askFocus()
        applyFocus(focusMode == 1)
    }

    private fun askFocus() {
        focusAskedAt = android.os.SystemClock.uptimeMillis()
        focusScanning = false
    }

    // (each status: once a focus asked for has settled, its sound: found, or not found; within 4 s,
    // not before 0.3 s unless it was seen scanning; AF's states: 1, 3 scanning, 2, 4 focused, 5, 6 not)
    private fun focusSound(af: Int) {
        if (focusAskedAt == 0L) return
        val t = android.os.SystemClock.uptimeMillis() - focusAskedAt
        if (t > 4000 || focusMode == 2 || recording) { focusAskedAt = 0; return }
        if (af == 1 || af == 3) { focusScanning = true; return }
        if (t < 300 && !focusScanning) return
        when (af) {
            2, 4 -> { beeps.focused(); focusAskedAt = 0 }
            5, 6 -> { beeps.focusFailed(); focusAskedAt = 0 }
        }
    }

    private fun focusWhole() {
        if (!cameraOpen || focusInfo[0] <= 0) return
        focusPoint = null
        focusPointView = null
        setFocusMode(0)
    }

    // The bar: the closest focus on the left, infinity on the right; diopters as the square of the
    // way from the right (fine steps far off, where most of the range is near)
    // The scale's marks: distances (∞, 3 m ... the closest), or diopters if the lens isn't calibrated;
    // none too close to the last
    private fun focusTicks(): List<Pair<Int, String>> {
        val max = focusInfo[1]
        if (max <= 0) return emptyList()
        val wanted = if (focusInfo[3] == 0f) listOf(0f, max / 4, max / 2, max).map { it to String.format(Locale.US, "%.1fD", it) }
        else listOf(0f to "∞", 1 / 3f to "3m", 1 / 1.5f to "1.5m", 1f to "1m", 2f to "50", 3.33f to "30", 5f to "20", 10f to "10", 20f to "5", 50f to "2")
            .filter { it.first <= max } + listOf(max to if (max >= 1) "${(100 / max).roundToInt()}" else String.format(Locale.US, "%.1fm", 1 / max))
        val out = mutableListOf<Pair<Int, String>>()
        for ((d, label) in wanted) {
            val p = dioptersToBar(d)
            if (out.none { abs(it.first - p) < 90 }) out.add(p to label)
        }
        return out
    }

    private fun barToDiopters(p: Int): Float {
        val u = 1 - p / 1000f
        return focusInfo[1] * u * u
    }

    private fun dioptersToBar(d: Float): Int =
        if (focusInfo[1] <= 0) 1000 else ((1 - sqrt((d / focusInfo[1]).coerceIn(0f, 1f))) * 1000).roundToInt()

    private fun focusLabel(d: Float): String = when {
        focusInfo[3] == 0f -> String.format(Locale.US, "%.2f D", d)   // (uncalibrated: no distances)
        d < 0.05f -> "∞"
        d < 1f -> String.format(Locale.US, "%.1f m", 1 / d)
        else -> String.format(Locale.US, "%.0f cm", 100 / d)
    }

    // The lens as it is (the status): AF's distance on the bar; the box's colour by AF's state
    private fun showFocus(s: Status) {
        if (!s.open || focusInfo[0] <= 0) return
        focusSound(s.afState)
        val white = 0xFFFFFFFF.toInt()
        val color = when (s.afState) {
            2, 4 -> 0xFF4CDB4C.toInt()   // focused (passively, locked)
            5, 6 -> 0xFFFF5050.toInt()   // not
            else -> white                // scanning, inactive
        }
        // (MF too: where the lens is, as it follows the bar)
        if (focusMode != 2) focusScale.progress = dioptersToBar(s.focusDiopters)
        focusScale.valueText = focusLabel(s.focusDiopters)
        focusScale.valueColor = if (focusMode == 2) white else color
        if (focusPointView != null) showFocusBox(color)
    }

    // --- the recording's frame ---

    // {width, height, x, y} of the recording in the raw frame, for the format chosen (null: no camera)
    // (the camera busy a moment (another thread on it: auto's updates, a setting): the last answer
    // for the same crop, so the status bar's size and codec don't blink out and a REC tap isn't lost)
    private var areaFor: List<Int>? = null
    private var areaLast: IntArray? = null

    private fun recordArea(): IntArray? {
        val f = format ?: return null
        val args = if (f.free) listOf(freeCrop[0], freeCrop[1], freeCrop[2], freeCrop[3]) else listOf(f.cropWidth, f.cropHeight, 0, 0)
        val a = Native.recordArea(args[0], args[1], args[2], args[3], 1)
        if (a[4] < 0) return if (areaFor == args) areaLast else null
        areaFor = args
        areaLast = if (a[4] == 0) null else a
        return areaLast
    }

    // --- white balance ---

    // The choice to the camera (a slider's many: the worker sets the latest, once)
    private fun applyWb() {
        if (wbQueued) return
        wbQueued = true
        worker.execute {
            wbQueued = false
            val i = wbIndex
            val ok = when {
                i == WB_MANUAL && wbR > 0 && wbB > 0 -> Native.setWhiteBalance(0, 0, 0, wbR, wbB)
                i == WB_MANUAL -> Native.setWhiteBalance(1, 0, 0, 0f, 0f)   // (none set yet: auto)
                else -> Native.setWhiteBalance(WBS[i].awbMode, 0, 0, 0f, 0f)
            }
            if (!ok) ui.post { toast("WB: ${Native.lastError()}") }
        }
    }

    // Manual's white's temperature, for its balloon (by the open lens's calibration; 0: none yet)
    private fun manualKelvin() = Native.wbTemperature(wbR, wbB).getOrElse(0) { 0f }.roundToInt()

    // Manual's white (R/G, B/G), kept and set
    private fun setManualWhite(r: Float, b: Float) {
        wbR = r
        wbB = b
        prefs.edit().putFloat("wbR", r).putFloat("wbB", b).apply()
        applyWb()
    }

    private fun measuredText(k: Float, t: Float, measured: Boolean) = String.format(Locale.US, "%s: R/G %.3f · B/G %.3f%s",
        if (measured) "measured" else "white", wbR, wbB,
        if (k > 0) String.format(Locale.US, " · ≈%d K, tint %+d", k.roundToInt(), t.roundToInt()) else "")

    // Manual's measure: the box's white, all four set by it
    private fun measureWb() {
        hud.wbPanel.setNote("measuring…")
        val (x, y) = wbBoxX to wbBoxY
        val size = wbBoxSize
        worker.execute {
            val v = Native.measureWhite(size, x, y)
            val e = if (v.size < 5) Native.lastError() else ""
            ui.post {
                overlay.flashMeasure(v.size >= 5)   // (the box: green, or red)
                if (v.size < 5) return@post hud.wbPanel.setNote(e)
                setManualWhite(v[0], v[2])
                hud.wbPanel.setGains(1 / v[0], 1 / v[2])
                hud.wbPanel.setTempTint(v[3].roundToInt(), v[4].roundToInt())
                hud.wbPanel.setNote(measuredText(v[3], v[4], true))
            }
        }
    }

    private val wbOpen get() = hud.wbPanel.visibility == View.VISIBLE

    private fun openWbPanel() {
        stopCropEdit()
        if (magnify > 1) setMagnify(1f, 0.5f, 0.5f)   // (the box is on the whole frame)
        hud.openWb()
        if (wbR > 0 && wbB > 0) {
            // (Manual's white: its gains, its temperature and tint)
            hud.wbPanel.setGains(1 / wbR, 1 / wbB)
            val t = Native.wbTemperature(wbR, wbB)
            if (t.size >= 2) hud.wbPanel.setTempTint(t[0].roundToInt(), t[1].roundToInt())
            hud.wbPanel.setNote(measuredText(t.getOrElse(0) { 0f }, t.getOrElse(1) { 0f }, false))
        } else {
            // (none yet: the sliders at auto's temperature, nothing set until one moves or Measure)
            val n = Native.wbNeutral(lastAutoKelvin.toFloat(), 0f)
            hud.wbPanel.setTempTint(lastAutoKelvin / 50 * 50, 0)
            if (n.size >= 3) hud.wbPanel.setGains(1 / n[0], 1 / n[2])
            hud.wbPanel.setNote("tap something white or grey, lit: the box measures it (pinch: its size)")
        }
        overlay.setMeasureBox(wbBoxSize, wbBoxX, wbBoxY)
        showFocusBox()   // (off meanwhile)
    }

    private fun closeWbPanel() {
        hud.closeWb()
        overlay.setMeasureBox(0f, wbBoxX, wbBoxY)
        showFocusBox()
    }

    // --- the free crop, full screen ---

    private fun freeKey() = cameras.getOrNull(cameraIndex)?.let { "free ${it.id}/${it.physicalId} ${size.width}x${size.height}" }

    // the lens's and output's free crop; at first, 16:9 three quarters of the width across, centred
    private fun loadFree() {
        freeRatio = prefs.getFloat("freeRatio", 0f)
        val v = freeKey()?.let { prefs.getString(it, null) }?.split(' ')?.mapNotNull { it.toIntOrNull() }
        freeCrop = if (v != null && v.size == 4) v.toIntArray() else {
            val w = size.width * 3 / 4 / 8 * 8
            intArrayOf(w, minOf(size.height, w * 9 / 16) / 2 * 2, 0, 0)
        }
    }

    private fun saveFree() {
        freeKey()?.let { prefs.edit().putString(it, freeCrop.joinToString(" ")).apply() }
    }

    // The free crop's frame dragged on the preview (its bar in the record buttons' place)
    private fun editCrop() {
        if (format?.free != true) return hud.message("a free format first")
        if (recording) return hud.message("not while recording")
        val a = recordArea() ?: return hud.message("the camera isn't ready")
        if (magnify > 1) setMagnify(1f, 0.5f, 0.5f)
        closeWbPanel()   // (its place the crop's bar's)
        overlay.startEdit(a[2], a[3], a[0], a[1], size.width, size.height, modes.sensorOrientation, modes.front)
        // (the shape kept as it was locked, if the frame has it still; else free: the frame not changed)
        if (freeRatio > 0 && kotlin.math.abs(a[0].toFloat() / a[1] - freeRatio) > 0.02f * freeRatio) freeRatio = 0f
        hud.openCrop(freeRatio)
        overlay.setRatio(freeRatio)
        showCropInfo()
    }

    private fun stopCropEdit() {
        if (!overlay.editing) return
        overlay.stopEdit()
        hud.closeCrop()
        updateOverlay()
        showStatus()
    }

    // the frame's size, shape and data rate, as it is dragged
    private fun showCropInfo() {
        val (w, h) = freeCrop[0] to freeCrop[1]
        if (h <= 0) return
        hud.cropBar.setInfo(String.format(Locale.US, "%d×%d · %.2f:1 · ≈%.0f MB/s", w, h, w.toDouble() / h, estimateMBs(w, h, rawBits)))
    }

    private fun setFullScreen(on: Boolean) {
        overlay.fullScreen = on
        prefs.edit().putBoolean("fullScreen", on).apply()
        if (magnify > 1) setMagnify(magnify, magnifyX, magnifyY)   // (the focus region's size: as the box's, boxScale)
        if (on && format?.cropped != true) hud.message("full screen: in a crop")
    }

    // The aids and scopes as chosen: the preview's, the scope's, the camera's; kept
    private fun applyAssist() {
        preview.setAid(aid, Assist.ZEBRA_AT[zebraIndex], Assist.GREY_AT[greyIndex])
        preview.setPeaking(if (peaking > 0) Assist.PEAK_RGB[peaking] else null, Assist.PEAK_AT[peakLevel])
        hud.showScope(scopeKind, Assist.GREY_AT[greyIndex])
        overlay.grid = gridIndex
        overlay.spiral = spiralWay
        prefs.edit().putInt("aid", aid).putInt("zebra", zebraIndex).putInt("grey", greyIndex).putInt("scope", scopeKind)
            .putInt("grid", gridIndex).putInt("spiral", spiralWay).putInt("magnifier", magnifier)
            .putInt("peaking", peaking).putInt("peakLevel", peakLevel).apply()
        sendScopes()
    }

    // What the camera makes of its frames for them, and the waveform's across: left to right as
    // the controls are turned, the raw frame's way (again as the phone turns: each status tick)
    private fun sendScopes() {
        val what = (if (aid != 0) Assist.OVERLAY else 0) or Assist.SCOPE_WHAT[scopeKind]
        val (dx, dy) = when (hud.turned) { -90 -> 0f to -1f; 90 -> 0f to 1f; else -> 1f to 0f }
        val (u0, v0) = overlay.toSensor(0.5f, 0.5f, modes.sensorOrientation, modes.front)
        val (u1, v1) = overlay.toSensor(0.5f + 0.25f * dx, 0.5f + 0.25f * dy, modes.sensorOrientation, modes.front)
        val axis = if (kotlin.math.abs(u1 - u0) >= kotlin.math.abs(v1 - v0)) 0 else 1
        val reversed = if (axis == 0) u1 < u0 else v1 < v0
        val grey = Assist.GREY_AT[greyIndex]
        val key = "$what $axis $reversed $grey"
        if (key == scopesSent) return
        scopesSent = key
        Native.setScopes(what, axis, reversed, grey)
    }

    private fun updateOverlay() {
        // (the raw frame's size first, whatever the area: the magnifier's and the aids' mapping)
        preview.setRawSize(size.width, size.height)
        val a = recordArea() ?: return
        overlay.show(a[2], a[3], a[0], a[1], size.width, size.height, modes.sensorOrientation, modes.front)
    }

    // --- recording and stills ---

    // DCIM/MLVCam on the destination (shared: the gallery, a computer over USB)
    private fun outputDir(d: Destination = dest): File {
        val dir = File(d.root, "DCIM/MLVCam")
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
            .setMessage("To record to the USB drive, choose it (its top folder: the files go in DCIM/MLVCam on it) on the next screen and allow access.")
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
            toast("That's on the phone: plug the drive in again and choose it")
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

    // Whether recordings can go there, no file made to find out: a drive while it answers; else the
    // volume mounted for writing, the app allowed files of any type on it (an MLV isn't a media
    // type: "all files access" from Android 11, the storage permission before), and its folder there
    // and writable
    private fun canWrite(d: Destination): Boolean {
        if (d.drive != null) return d.drive.label() != null
        if (Environment.getExternalStorageState(d.root) != Environment.MEDIA_MOUNTED) return false
        val allowed = if (Build.VERSION.SDK_INT >= 30) Environment.isExternalStorageManager()
            else checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED
        val dir = outputDir(d)
        return allowed && dir.isDirectory && dir.canWrite()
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
                .setMessage("MLVCam records to DCIM/MLVCam. Android lets an app write MLV files there only with \"All files access\": allow it on the next screen.")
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
        if (!storageReady(true)) return
        val a = recordArea() ?: return
        if (saving && !roomForAnother(a)) return toast("Still saving the last recording: not enough memory for another yet")
        // (a name of its own: one started in the second the last one did is the next letter's)
        val base = "M${stamp()}"
        var path = File(outputDir(), "$base.MLV").absolutePath
        var next = 'A'
        while (path in savingPaths || File(path).exists()) path = File(outputDir(), "$base${next++}.MLV").absolutePath
        recordPath = path
        recordDest = dest
        // a drive may be FAT32 (no file of 4 GB): split under it there, as ML on a card (.M00, .M01...)
        val split = if (dest.removable) (4L shl 30) - (1L shl 20) else 0L
        val c = codec
        val v21 = mlv21   // (the file: MLV 2.1, the phone blocks native)
        val ring = ringMb()
        val (sx, sy) = if (format?.free == true) freeCrop[2] to freeCrop[3] else 0 to 0
        recording = true
        recordButton.isActivated = true
        setModeControls(false)
        val start = Runnable {
            pendingStart = null
            worker.execute {
                if (!Native.startRecording(path, a[0], a[1], sx, sy, 1, c, v21, ring, split, recordDest?.drive)) {
                    val e = Native.lastError()
                    ui.post {   // (the screen's state on its thread: a tap meanwhile saw it recording)
                        recording = false
                        recordButton.isActivated = false
                        setModeControls(true)
                        toast("Record: $e")
                    }
                }
            }
        }
        // (its sound first, the recording once it's over: not in the recording's sound)
        if (beeps.on) {
            beeps.recordStart()
            pendingStart = start
            ui.postDelayed(start, 450)
        } else {
            start.run()
        }
    }

    // On a thread of its own: the camera (preview, stills) goes on while the last frames are written
    private fun stopRecording() {
        pendingStart?.let {   // (stopped before it started, in its sound: nothing recorded)
            ui.removeCallbacks(it)
            pendingStart = null
            recording = false
            recordButton.isActivated = false
            setModeControls(true)
            return
        }
        recording = false
        savingCount.incrementAndGet()
        recordButton.isActivated = false
        recordButton.warn = false
        setModeControls(true)
        // (its sound once the recording has let the microphone go: stopRecording does at once)
        ui.postDelayed({ beeps.recordStop() }, 150)
        val path = recordPath   // (this one's: the next may start while it's saved)
        val where = recordDest ?: dest
        savingPaths.add(path)
        // (the storage's speed, as this one wrote: kept for its marks, once it has written enough)
        if (recWriteMBs > 0) prefs.edit().putFloat(speedKey(where), recWriteMBs.toFloat()).apply()
        recWriteMBs = 0.0
        worker.execute {   // (after a start still queued)
            Thread {
                val t0 = System.nanoTime()
                val ok = Native.stopRecording()
                val e = if (ok) "" else Native.lastError()
                Log.i(TAG, "stop took ${(System.nanoTime() - t0) / 1000000} ms")
                savingPaths.remove(path)
                savingCount.decrementAndGet()
                ui.post {
                    if (path.isNotEmpty() && where.drive == null) scan(path)
                    toast(if (ok) "Saved in ${where.label}: DCIM/MLVCam" else "Recording failed: $e")
                    if (!recording) chooseDestination()
                    applyMic()   // (one plugged in or out meanwhile)
                }
            }.start()
        }
    }

    // The recorder's screen: wide colour (Display P3) where the screen has it; no HDR (the
    // preview's Android's, SDR); the browser's own while it's open
    private val recorderScreen by lazy { if (Screens.kind(this) != SCREEN_SRGB) SCREEN_P3 else SCREEN_SRGB }

    private var filesBack: Any? = null   // (Back closing the browser: API 33's callback)

    private fun openFiles() {
        // (the window HDR while browsing: the thumbnails as the player shows them, and the screen's
        // brightness steady going to the player and back; the camera's screen as ever after)
        Screens.show(window, hud.filesPanel.screen)
        hud.openFiles()
        standbyCamera()   // (its preview keeps the last frame; back on as the browser closes)
        if (Build.VERSION.SDK_INT >= 33 && filesBack == null) {
            val cb = android.window.OnBackInvokedCallback { hud.backFiles() }
            onBackInvokedDispatcher.registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, cb)
            filesBack = cb
        }
    }

    @Deprecated("Back before API 33")
    override fun onBackPressed() {
        if (hud.filesOpen) hud.backFiles() else @Suppress("DEPRECATION") super.onBackPressed()
    }

    private var micExternal = false   // (asked for: an external microphone, when one is plugged in)
    private var micDevice = -1        // (the one set)

    // The inputs: the phone's microphone, and the first one plugged in (USB, a headset's, a line in)
    private fun mics(): Pair<AudioDeviceInfo?, AudioDeviceInfo?> {
        val all = getSystemService(AudioManager::class.java).getDevices(AudioManager.GET_DEVICES_INPUTS)
        val phone = all.firstOrNull { it.type == AudioDeviceInfo.TYPE_BUILTIN_MIC }
        val ext = all.firstOrNull { it.type in EXTERNAL_MICS }
        return phone to ext
    }

    private fun micName(d: AudioDeviceInfo): String {
        val kind = when (d.type) {
            AudioDeviceInfo.TYPE_WIRED_HEADSET -> "headset"
            AudioDeviceInfo.TYPE_USB_DEVICE, AudioDeviceInfo.TYPE_USB_HEADSET, AudioDeviceInfo.TYPE_USB_ACCESSORY -> "USB"
            AudioDeviceInfo.TYPE_LINE_ANALOG, AudioDeviceInfo.TYPE_LINE_DIGITAL -> "line in"
            else -> "external"
        }
        val name = d.productName?.toString()?.trim().orEmpty()
        return if (name.isEmpty() || name == android.os.Build.MODEL) kind else "$kind: $name"
    }

    // The microphone as asked and as plugged in: set (not while recording: after it), the panel told
    // (microphones plugged in or out: followed while the activity lives)
    private val micWatch = object : AudioDeviceCallback() {
        override fun onAudioDevicesAdded(added: Array<out AudioDeviceInfo>) = applyMic()
        override fun onAudioDevicesRemoved(removed: Array<out AudioDeviceInfo>) = applyMic()
    }

    private fun applyMic() {
        val (phone, ext) = mics()
        val want = if (micExternal && ext != null) ext.id else phone?.id ?: 0
        hud.soundMic(micExternal, ext?.let { micName(it) }) { e ->
            micExternal = e
            prefs.edit().putBoolean("micExternal", e).apply()
            applyMic()
        }
        if (want == micDevice || recording || saving) return
        micDevice = want
        worker.execute { if (!Native.setMicrophone(want)) ui.post { toast("Microphone: ${Native.lastError()}") } }
    }

    private fun setModeControls(on: Boolean) {
        for (v in listOf<View>(lensChips, formatPill, fpsPill, codecPill, soundBox, hud.mlv)) v.isEnabled = on
        lockBox.isEnabled = on && !manual
    }

    private fun takeStill() {
        if (!cameraOpen || !storageReady(true)) return
        // (four on their way to the storage already: none taken, no shutter's sound)
        if (stillsPending >= STILLS_MAX) return toast("Still saving the last stills…")
        beeps.shutter(recording)
        val path = File(outputDir(), "IMG_${stamp()}_${System.currentTimeMillis() % 1000}.dng").absolutePath
        val lossless = codec != 0   // (the stills as the video: LJ92 unless uncompressed)
        val drive = dest.drive
        worker.execute {
            if (!Native.takeStill(path, lossless, drive)) {
                val e = Native.lastError()
                ui.post { toast("Still: $e") }
            }
        }
    }

    // --- the figures ---

    // (Exit asked: the app goes once nothing's being saved; meanwhile it says so, a second tap
    // cancels)
    private var exiting = false
    private var exitingNow = false

    private fun exitWhenSaved(asked: Boolean = false) {
        if (!exiting || exitingNow) return
        val s = Status(Native.status())
        if (recording) { exiting = false; hud.showExiting(false); return }
        if (s.saving > 0 || s.stillsPending > 0 || savingCount.get() > 0) {
            if (asked) hud.message("exit: when the saving is done (tap again: stay)")
            return
        }
        exitingNow = true
        finishAndRemoveTask()
    }

    private val statusTick = object : Runnable {
        override fun run() {
            if (exiting) exitWhenSaved()
            showStatus()
            ui.postDelayed(this, 250)
        }
    }

    // MB/s a mode takes, about: the codec's bits a pixel at 10 bits (LJ92: real phone frames 3.9 to
    // 4.8; lossy LJ92 saves more the brighter the scene), a bit more a bit of depth past 10; packed
    // at its bits
    private fun estimateMBs(w: Int, h: Int, bits: Int, rate: Int = fps, k: Int = codec): Double {
        val bpp = CODECS[k].bitsPerPixel?.let { it + 0.7 * (bits - 10) } ?: bits.toDouble()
        return w.toDouble() * h * rate * bpp / 8 / 1e6
    }

    // The storage's speed for recordings, MB/s, as the last recording there wrote (0: none yet)
    private fun speedKey(d: Destination) = "writeMBs:" + (d.drive?.tree?.toString() ?: d.root.path)
    private fun storageMBs(): Double = prefs.getFloat(speedKey(recordDest.takeIf { recording } ?: dest), 0f).toDouble()

    // Another recording while one's still being written: its buffer as big as ever, if the phone has
    // the memory for it (its buffer and staging frames, over Android's low-memory line twice over)
    private fun roomForAnother(a: IntArray): Boolean {
        val mi = ActivityManager.MemoryInfo()
        (getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager).getMemoryInfo(mi)
        val need = ringMb().toLong() shl 20
        val staging = 6L * a[0] * a[1] * 2
        return mi.availMem - need - staging > 2 * mi.threshold
    }

    // The storage's speed, as it is: the bytes a recording wrote a second while its writer was
    // behind (its buffer a tenth full or more: writing all the time), in 2 s windows (kept for its
    // marks as it stops); and a saving's, its bytes left going down a second (alone: none recording)
    private fun speedStep(s: Status) {
        val now = SystemClock.uptimeMillis()
        if (s.recording && s.ringSize > 0 && s.ringUsed * 10 >= s.ringSize) {
            if (speedFrom == 0L) { speedFrom = now; speedBytes = s.bytes.toDouble() }
            else if (now - speedFrom >= 2000) {
                val mbs = (s.bytes - speedBytes) / 1e6 / ((now - speedFrom) / 1e3)
                if (mbs > 0) recWriteMBs = if (recWriteMBs > 0) recWriteMBs * 0.7 + mbs * 0.3 else mbs
                speedFrom = now
                speedBytes = s.bytes.toDouble()
            }
        } else speedFrom = 0L
        if (s.saving > 0 && !s.recording && s.savingBytes >= 1e6) {
            if (drainFrom == 0L) { drainFrom = now; drainBytes = s.savingBytes }
            else if (now - drainFrom >= 1000) {
                val mbs = (drainBytes - s.savingBytes) / 1e6 / ((now - drainFrom) / 1e3)
                if (mbs > 0) drainMBs = if (drainMBs > 0) drainMBs * 0.6 + mbs * 0.4 else mbs
                drainFrom = now
                drainBytes = s.savingBytes
            }
        } else {
            drainFrom = 0L
            if (s.saving == 0) drainMBs = 0.0
        }
    }

    // "saving 340 MB · 4 s" (two or more: "saving 2 · …"): the recordings stopped, their bytes still
    // to write, at the storage's speed as they write; no time while another records (it shares the
    // storage); its frames all written, "saving · closing" (the file's last flush and its headers;
    // before the native side has it: "saving…")
    private fun savingText(s: Status): String {
        if (s.saving <= 0) return "saving…"
        val count = if (s.saving > 1) "saving ${s.saving} · " else "saving "
        val mb = s.savingBytes / 1e6
        if (mb < 1) return (if (s.saving > 1) count else "saving · ") + "closing"
        val speed = if (drainMBs > 0) drainMBs else storageMBs()
        val left = if (speed > 0 && !s.recording) String.format(Locale.US, " · %.0f s", kotlin.math.ceil(mb / speed)) else ""
        return count + String.format(Locale.US, "%.0f MB", mb) + left
    }

    // The choices that would record faster than the storage writes (its speed measured: none
    // before a recording there): amber in their drop-downs. Formats at the rate and codec as they
    // are, rates at the format and codec, codecs at the format and rate
    private fun markRates() {
        val speed = storageMBs()
        val bits = rawBits.coerceAtLeast(10)
        fun dims(f: Format?): Pair<Int, Int>? = when {
            f == null -> null
            f.free -> freeCrop[0] to freeCrop[1]
            else -> minOf(f.cropWidth, f.raw.width) to minOf(f.cropHeight, f.raw.height)
        }
        fun over(d: Pair<Int, Int>?, rate: Int, k: Int) = speed > 0 && d != null && estimateMBs(d.first, d.second, bits, rate, k) > speed
        val now = dims(format)
        formatPill.warned = modes.formats.indices.filter { i -> modes.formats[i].let { over(dims(it), minOf(fps, it.raw.maxFps), codec) } }.toSet()
        fpsPill.warned = fpsChoices().indices.filter { over(now, fpsChoices()[it], codec) }.toSet()
        codecPill.warned = CODECS.indices.filter { over(now, fps, it) }.toSet()
    }

    private var closedTicks = 0
    private var shownOpen = false

    private fun showStatus() {
        val s = Status(Native.status())
        if (s.open && !manual && s.iso > 0) lastExposureNs = s.exposureNs
        if (s.open && s.iso > 0) { seenIso = s.iso; seenNs = s.exposureNs }
        stillsPending = s.stillsPending
        speedStep(s)
        // (the buffer over half full: the storage behind, REC amber)
        recordButton.warn = recording && s.recording && s.ringUsed * 2 > s.ringSize
        hud.still.warn = s.stillsPending >= STILLS_MAX
        if (ticks % 4 == 0) markRates()
        capAe(s)
        priorityStep(s)
        if (s.bits > 0) rawBits = s.bits
        // (auto's: a preset's, or Manual's before a white is set: auto runs then)
        if (s.wbKelvin > 0 && (wbIndex != WB_MANUAL || wbR <= 0 || wbB <= 0)) lastAutoKelvin = s.wbKelvin
        if (ticks % 4 == 0) updateFree()
        sendScopes()
        if (!s.recording && ticks % 8 == 0) checkDrive()
        if (!s.recording) ++ticks   // (recording: counted below)
        if (recording && s.recording && s.failed) {   // (the storage gone, full...)
            stopRecording()   // (its toast says why)
        }
        if (s.recording && ++ticks % 16 == 0)   // (every 4 s, for adb logcat)
            Log.i(TAG, String.format(Locale.US, "rec %.0f s: %d written, %d dropped, %.0f MB, buffer %.0f MB, staging %d, encode %.1f ms",
                s.recordSeconds, s.written, s.dropped, s.bytes / 1e6, s.ringUsed / 1048576.0, s.stagingUsed, s.encodeMs))
        showFocus(s)
        // the toolbar: its parts apart, each the setting it opens (red for recording, amber for what
        // needs looking at); the status bar; the info panel (the info balloon's: the rate, the free
        // space, the focus's distance, the details)
        val line = mutableListOf<Seg>()   // (the toolbar: the settings)
        val info = mutableListOf<Seg>()   // (the status bar)
        val alerts = mutableListOf<Seg>()   // (warnings: under the toolbar)
        val more = android.text.SpannableStringBuilder()
        fun add(sb: android.text.SpannableStringBuilder, text: String, color: Int? = null) {
            val at = sb.length
            sb.append(text)
            if (color != null) sb.setSpan(android.text.style.ForegroundColorSpan(color), at, sb.length, 0)
        }
        // (the info panel's lines: larger than the details', in the text's colour or their own)
        var infoWarn = false
        fun line(text: String, color: Int? = null) {
            val at = more.length
            more.append(text).append('\n')
            more.setSpan(android.text.style.ForegroundColorSpan(color ?: Look.TEXT), at, at + text.length, 0)
            more.setSpan(android.text.style.RelativeSizeSpan(1.2f), at, at + text.length, 0)
        }
        if (!s.open) {
            cameras.getOrNull(cameraIndex)?.let { line.add(Seg("${it.label} closed", "lens")) }
        } else {
            val shutter = if (s.exposureNs > 0) "1/${(1e9 / s.exposureNs).toInt()}" else "-"
            if (s.recording) {
                val secs = s.recordSeconds.toInt()
                info.add(Seg(String.format(Locale.US, "● REC %02d:%02d:%02d", secs / 3600, secs / 60 % 60, secs % 60), "rec", Look.REC, samples = REC_W))
            } else {
                info.add(Seg("● STBY", "rec", Look.GOOD, samples = REC_W))
            }
            info.add(Seg(if (mlv21) "MLV 2.1" else "MLV 2.0", "mlv", samples = listOf("MLV 2.1")))
            // (the status bar's, before Info: the exposure aid and scope on, or "Assist")
            // (Assist: always so; dim while none of its aids is on)
            info.add(Seg("Assist", "assist", if (aid == 0 && scopeKind == 0 && peaking == 0) Look.DIM else null))
            // (the rate measured and the data rate: one balloon)
            val rate = String.format(Locale.US, "%.1f fps", s.measuredFps)
            val area = recordArea()
            if (area == null) line(rate)
            line.add(Seg("${s.fps} fps", "fps", samples = listOf("888 fps")))
            line.add(Seg(shutter, "shutter", samples = listOf("1/8888")))
            // (over the analog gain's top: amber; auto held under it: "AE cap" and how far down)
            line.add(Seg("ISO ${s.iso}", "iso", if (s.iso > modes.isoAnalog * 1.02) Look.WARN else null, samples = listOf("ISO 88888")))
            line.add(Seg(when {
                manual -> "M"
                lockBox.isChecked -> "AE·L"
                capHeld -> "AE cap"
                else -> "AE"
            }, "lock", samples = listOf("AE·L", "AE cap")))
            // (auto: the temperature it has, to a hundred; a preset by its name; Kelvin's as set;
            // Manual's, not measured yet: auto's meanwhile)
            val k = (s.wbKelvin + 50) / 100 * 100
            line.add(Seg(when {
                wbIndex == WB_MANUAL -> if (wbR > 0 && wbB > 0) manualKelvin().let { if (it > 0) "WB ${it}K" else "WB" } else "WB?"
                WBS[wbIndex].awbMode == 1 -> if (k > 0) "AWB ${k}K" else "AWB"
                else -> WBS[wbIndex].label
            }, "wb", samples = listOf("AWB 88800K", "Fluorescent")))
            // (the back ones by their zoom, the front ones whole: "front 18mm")
            // (as in its choices: zoom and 35 mm equivalent, "1× 24mm")
            cameras.getOrNull(cameraIndex)?.let { line.add(Seg(it.label, "lens", samples = cameras.map { c -> c.label })) }
            area?.let { a ->
                val mbs = estimateMBs(a[0], a[1], s.bits)
                line.add(Seg("${a[0]}×${a[1]}", "format", samples = listOf("8888×8888")))
                line.add(Seg(CODECS[codec].label, "codec", samples = CODECS.map { it.label }))
                // (over the storage's speed, as measured there: amber, and the speed)
                val speed = storageMBs()
                val over = speed > 0 && mbs > speed
                line(String.format(Locale.US, "%s ≈%.0f MB/s", rate, mbs) +
                    (if (speed > 0) String.format(Locale.US, ", storage %.0f", speed) else ""), if (over) Look.WARN else null)
                val to = recordDest.takeIf { recording } ?: dest
                // (a drive's free space is from its start: the recording's bytes off it)
                val free = if (to.drive != null && s.recording) freeBytes - s.bytes else freeBytes
                if (free >= 0) {
                    val minutes = (free / 1e6 / mbs / 60).toLong()
                    val where = if (to.drive != null) "${to.label} free" else "Free"
                    // (as wide as "888 GB ≈888 min": a terabyte and more in TB, a thousand minutes and more in hours)
                    val space = if (free >= 1e12) String.format(Locale.US, "%.1f TB", free / 1e12) else String.format(Locale.US, "%.0f GB", free / 1e9)
                    val time = if (minutes >= 1000) "≈${minutes / 60} h" else "≈$minutes min"
                    if (minutes < 2) infoWarn = true
                    line("$where $space $time", if (minutes < 2) Look.WARN else null)
                }
            }
            if (focusInfo[0] > 0) {
                line.add(Seg(focusChips.items.getOrElse(focusMode) { "AF" }, "focus", samples = focusChips.items))
                // (where the lens is: MF's, or AF's in its state's colour)
                line("Focus " + focusScale.valueText, if (focusMode == 2) null else focusScale.valueColor)
            }
            // (the toolbar's last; always there: a lens without it says so)
            line.add(Seg(if (!modes.ois) "no OIS" else if (hud.ois.isChecked) "OIS" else "OIS off", "ois",
                if (modes.ois && hud.ois.isChecked) null else Look.DIM, samples = listOf("OIS off", "no OIS")))
            // (warnings: their own line, each as wide as it can say)
            if (magnify > 1) alerts.add(Seg(String.format(Locale.US, "MAGNIFIED ×%.0f", magnify), "rec", Look.WARN, samples = listOf("MAGNIFIED ×88")))
            if (s.recording && s.dropped > 0) alerts.add(Seg("${s.dropped} DROPPED", "rec", Look.WARN, samples = listOf("88888 DROPPED")))
            if (s.recording && s.ringUsed * 2 > s.ringSize) alerts.add(Seg("BUFFER ${100 * s.ringUsed / s.ringSize.coerceAtLeast(1)}%", "rec", Look.WARN, samples = listOf("BUFFER 100%")))
            // (the recordings still being written: what's left and how long, at the storage's speed
            // as they write)
            if (saving) alerts.add(Seg(savingText(s), "rec", Look.WARN, samples = listOf("saving 2 · 8888 MB · 88 s")))
            if (s.stillsPending > 0) {
                val left = if (s.stillMs > 0) String.format(Locale.US, " · %.0f s", kotlin.math.ceil(s.stillsPending * s.stillMs / 1000)) else ""
                alerts.add(Seg((if (s.stillsPending == 1) "saving still" else "saving ${s.stillsPending} stills") + left, "rec",
                    if (s.stillsPending >= STILLS_MAX) Look.WARN else null, samples = listOf("saving 4 stills · 88 s")))
            }
            // (false colour on: its legend, in stops from the clip, middle grey where the panel says)
            if (aid == 2) {
                fun st(v: Float) = (if (v == Math.round(v).toFloat()) "${Math.round(v)}" else String.format(Locale.US, "%.1f", v)).replace("-", "−")
                val g = Assist.GREY_AT[greyIndex]
                add(more, "False colour, stops from clip\n")
                for ((colour, text) in listOf(
                    0xFFFF0000.toInt() to "clipped",
                    0xFFFFEB00.toInt() to "${st(-1f)} to 0",
                    0xFFFF8CBF.toInt() to "${st(g + 0.5f)} to ${st(g + 1.5f)}",
                    0xFF40D940.toInt() to "${st(g - 0.5f)} to ${st(g + 0.5f)} grey",
                    0xFF2659FF.toInt() to "${st(-9f)} to ${st(-8f)}",
                    0xFF8C1ACC.toInt() to "under ${st(-9f)}")) {
                    val at = more.length
                    add(more, "■ ", colour)
                    more.setSpan(android.text.style.RelativeSizeSpan(1.3f), at, at + 1, 0)
                    add(more, text + "\n")
                }
            }
            // the details
            add(more, String.format(Locale.US, "RAW %dx%d %d-bit", s.rawWidth, s.rawHeight, s.bits))
            hud.infoWarn = infoWarn
            // (short lines: the panel kept narrow, clear of the record button)
            if (s.soundChannels > 0 && soundBox.isChecked) add(more, String.format(Locale.US, "\nsound %s%s", if (s.soundChannels == 2) "stereo" else "mono",
                if (s.soundOverruns > 0) ", lost ${s.soundOverruns}×" else ""), if (s.soundOverruns > 0) Look.WARN else null)
            if (s.recording) {
                val mbps = if (s.recordSeconds > 0) s.bytes / s.recordSeconds / 1e6 else 0.0
                val capacity = if (s.encodeMs > 0) s.encoders * 1000 / s.encodeMs else 0.0
                add(more, String.format(Locale.US, "\n%d frames, %d dropped\n%.0f MB, %.0f MB/s\nbuffer %.0f/%.0f MB\nstaging %d/%d, no meta %d\nencode %.1f ms (≤%.0f fps)",
                    s.written, s.dropped, s.bytes / 1e6, mbps, s.ringUsed / 1048576.0, s.ringSize / 1048576.0, s.stagingUsed,
                    s.stagingSize, s.withoutMeta, s.encodeMs, capacity))
            }
            // (the phone's load, what Android lets an app know: Load; hot and over, amber)
            load.sample()
            if (load.appCpu >= 0) add(more, String.format(Locale.US, "\napp CPU %.0f%%", load.appCpu))
            if (load.clocksGHz.isNotEmpty()) add(more, "\nCPU " + load.clocksGHz.joinToString(" · ") { String.format(Locale.US, "%.2f", it) } + " GHz")
            if (load.gpuMHz > 0) add(more, if (load.gpuMaxMHz > 0) "\nGPU ${load.gpuMHz} of ${load.gpuMaxMHz} MHz" else "\nGPU ${load.gpuMHz} MHz")
            if (load.thermal >= 0) {
                val hot = load.thermal >= android.os.PowerManager.THERMAL_STATUS_MODERATE
                if (hot) hud.infoWarn = true
                val room = if (load.headroom.isNaN()) "" else String.format(Locale.US, " %.0f%%", load.headroom)
                add(more, "\nheat$room, ${Load.thermalName(load.thermal)}", if (hot) Look.WARN else null)
            }
        }
        // (the camera opening again for a new choice: the balloons kept as they were until its
        // frames come, not "closed", "ISO 0" or without their sizes a moment; longer than 3 s, said)
        val streaming = s.open && s.measuredFps > 0 && recordArea() != null
        if (streaming) { closedTicks = 0; shownOpen = true }
        if (streaming || !shownOpen || ++closedTicks > 12) hud.setStatus(line, info, more, alerts)
        hud.setSound(s.soundChannels, s.soundOverruns > 0)
        val still = Native.lastStill()
        if (still.isNotEmpty() && still != lastStillShown) {
            lastStillShown = still
            if (!still.startsWith("/usb/")) scan(still)
            toast("DNG: ${File(still).name}")
        }
        val err = if (s.open) Native.lastError() else ""
        if (err.isNotEmpty()) toast(err)
    }

    private fun toast(text: String) = hud.message(text)   // (in the layer: upright as it is)

    companion object {
        const val TAG = "MLVCam"
        const val REQUEST_DRIVE = 3
        const val MEASURE_SIZE = 0.125f   // (Manual WB's box: its side, of the frame's height; a pinch from 3% to 60%)
        const val MEASURE_MIN = 0.03f
        const val MEASURE_MAX = 0.6f
    }
}

// Where recordings go: the phone's shared storage, or a removable drive's root
// (drive: a USB drive's folder through documents, root then only names the files)
data class Destination(val label: String, val root: File, val removable: Boolean, val drive: Drive? = null) {
    fun same(o: Destination) = label == o.label && root == o.root && drive?.tree == o.drive?.tree
}

// (the stills on their way to the storage at most: the native queue's 3 and the one being written)
private const val STILLS_MAX = 4

// (the recording state's balloon: as wide as its widest)
private val REC_W = listOf("● REC 88:88:88", "● STBY")
