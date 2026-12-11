// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// What can be recorded: the cameras with RAW output (a logical camera's own lenses too: the
// ultrawide, the telephoto), each one's frames (formats: a RAW16 output, cropped or not), frame
// rates, ISO range; the codecs, ISOs and shutter speeds offered.
package org.mlvcam.app

import android.graphics.ImageFormat
import android.os.Build
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import android.util.Log
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.roundToInt

// A camera to record from: a logical camera (id) or one of its lenses (physicalId)
data class CameraChoice(val id: String, val physicalId: String, val label: String) {
    val key get() = if (physicalId.isEmpty()) id else "$id/$physicalId"
}

private fun hasRaw(c: CameraCharacteristics): Boolean {
    val caps = c.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES) ?: intArrayOf()
    val sizes = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)?.getOutputSizes(ImageFormat.RAW_SENSOR)
    return caps.contains(CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_RAW) && !sizes.isNullOrEmpty()
}

// The 35 mm equivalent focal length (from the diagonal)
private fun equivalentMm(c: CameraCharacteristics): Double {
    val f = c.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)?.firstOrNull() ?: return 0.0
    val s = c.get(CameraCharacteristics.SENSOR_INFO_PHYSICAL_SIZE) ?: return 0.0
    return f * 43.27 / hypot(s.width.toDouble(), s.height.toDouble())
}

// Every view with RAW output once (a logical camera before its physical ones), back ones by
// focal length, then front: "0.5× 13mm", "1× 24mm", "2× 49mm", "5× 113mm", "front 20mm". A lens
// can come twice: whole, and as its sensor's middle read pixel for pixel (Pixel: "in-sensor
// zoom", its own physical camera, the sensor's size half: twice the focal length's view)
fun findCameras(cm: CameraManager): List<CameraChoice> {
    class Lens(val id: String, val physicalId: String, val front: Boolean, val focal: Float, val mm: Double)
    val lenses = mutableListOf<Lens>()
    fun add(id: String, physicalId: String, c: CameraCharacteristics) {
        if (!hasRaw(c)) return
        val front = c.get(CameraCharacteristics.LENS_FACING) == CameraMetadata.LENS_FACING_FRONT
        val focal = c.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)?.firstOrNull() ?: 0f
        val mm = equivalentMm(c)
        // (a view once: the same lens again, or another's crop as wide as a lens there is (the
        // Pixel's ultrawide's middle: the main lens's view, and its camera fails anyway))
        if (lenses.any { it.front == front && abs(it.mm - mm) <= 0.03 * mm }) return
        lenses.add(Lens(id, physicalId, front, focal, mm))
    }
    for (id in cm.cameraIdList) {
        val c = try { cm.getCameraCharacteristics(id) } catch (e: Exception) { continue }
        add(id, "", c)
        for (p in c.physicalCameraIds) {
            try { add(id, p, cm.getCameraCharacteristics(p)) } catch (e: Exception) { Log.w(MainActivity.TAG, "camera $id/$p: $e") }
        }
    }
    val main = lenses.firstOrNull { !it.front && it.physicalId.isEmpty() }?.mm ?: 0.0
    fun zoom(mm: Double): String {
        val z = ((mm / main) * 10).roundToInt() / 10.0
        return if (z == z.toInt().toDouble()) "${z.toInt()}×" else "$z×"
    }
    return lenses.sortedWith(compareBy({ it.front }, { it.mm })).map {
        val mm = "${it.mm.roundToInt()}mm"
        CameraChoice(it.id, it.physicalId, if (it.front) "front $mm" else if (main > 0) "${zoom(it.mm)} $mm" else mm)
    }
}

data class RawSize(val width: Int, val height: Int, val maxFps: Int)

// A recorded frame: a RAW16 output, a centred crop of it (the stored size), as fast as the output goes.
// `free`: a crop of any size and place in the output, drawn on the preview (its size: the output's here)
data class Format(val raw: RawSize, val cropWidth: Int, val cropHeight: Int, val label: String, val free: Boolean = false) {
    val key get() = if (free) "${raw.width}x${raw.height}/free" else "${raw.width}x${raw.height}/${cropWidth}x$cropHeight"
    val cropped get() = free || cropWidth < raw.width || cropHeight < raw.height
}

// A camera's RAW16 outputs (largest first) with their fastest frame rate, its fixed AE frame
// rates, ISO range; `formats`: what can be recorded from them
class CameraModes(val sizes: List<RawSize>, val fixedFps: List<Int>, val sensorOrientation: Int, val front: Boolean,
                  val manual: Boolean, val isoMin: Int, val isoMax: Int, private val activeWidth: Int, val ois: Boolean = false,
                  // ISO: the base (isoMin: gain 1) to the analog gain's top (above it the sensor's
                  // digital gain alone: brighter numbers, no less noise, highlights clipped sooner)
                  val isoAnalog: Int = isoMax,
                  // measured (ISO_MARKS): where a cleaner gain stage starts, and above which raising
                  // ISO no longer lowers the noise against the light (none: not measured)
                  val isoClean: List<Int> = emptyList(), val isoInvariant: Int = 0) {

    // Each output whole, at 16:9 and 2.39:1, and (not binned by the sensor) centred windows of
    // the usual sizes, pixel for pixel: the same frame twice (the same size, shape and field of
    // view, as 16:9 from 4:3 and a 16:9 output) only once, from the faster output
    val formats: List<Format> by lazy {
        class F(val f: Format, val fov: Int, val fps: Int)
        val all = mutableListOf<F>()
        val free = mutableListOf<Format>()
        for (s in sizes) {
            val scale = if (activeWidth > 0) (activeWidth.toDouble() / s.width).roundToInt().coerceAtLeast(1) else 1
            val binned = if (scale > 1) " binned" else ""
            fun add(w: Int, h: Int, tag: String) {
                val e = w and 1.inv()
                val f = h and 1.inv()
                all.add(F(Format(s, e, f, "$e×$f $tag$binned".trim()), e * scale, s.maxFps))
            }
            val a = s.width.toDouble() / s.height
            add(s.width, s.height, when { abs(a - 4.0 / 3) < 0.03 -> "4:3"; abs(a - 16.0 / 9) < 0.03 -> "16:9"; else -> "" })
            for ((tag, r) in listOf("16:9" to 16.0 / 9, "2.39:1" to 2.39))
                if (r > a + 0.03) add(s.width, (s.width / r).toInt(), tag)
            if (scale == 1) {
                for ((w, h) in listOf(3840 to 2160, 2560 to 1440, 1920 to 1080))
                    if (w < s.width && h < s.height) add(w, h, "crop")
                // (a free crop in each output not binned: the larger the frame, the slower it may be)
                if (free.none { it.raw.width == s.width && it.raw.height == s.height })
                    free.add(Format(s, s.width, s.height, "${s.width}×${s.height} free", true))
            }
        }
        val kept = mutableListOf<F>()
        for (c in all.sortedWith(compareByDescending<F> { it.fps }.thenByDescending { it.f.cropWidth.toLong() * it.f.cropHeight })) {
            val shape = c.f.cropWidth.toDouble() / c.f.cropHeight
            if (kept.none { abs(it.f.cropWidth.toDouble() / it.f.cropHeight - shape) < 0.03 * shape && abs(it.fov - c.fov) < 0.03 * c.fov &&
                        abs(it.f.cropWidth - c.f.cropWidth) < 0.03 * c.f.cropWidth })
                kept.add(c)
        }
        kept.sortedWith(compareByDescending<F> { it.fov }.thenByDescending { it.f.cropWidth.toLong() * it.f.cropHeight }).map { it.f } + free
    }

    companion object {
        // (a physical camera's own characteristics; what they lack from its logical camera's)
        fun of(cm: CameraManager, cam: CameraChoice): CameraModes {
            val logical = cm.getCameraCharacteristics(cam.id)
            val c = if (cam.physicalId.isEmpty()) logical else cm.getCameraCharacteristics(cam.physicalId)
            fun <T> get(k: CameraCharacteristics.Key<T>): T? = c.get(k) ?: logical.get(k)
            val map = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)
            val sizes = (map?.getOutputSizes(ImageFormat.RAW_SENSOR) ?: arrayOf()).map {
                val d = map!!.getOutputMinFrameDuration(ImageFormat.RAW_SENSOR, it)
                RawSize(it.width, it.height, if (d > 0) (1e9 / d + 0.01).toInt() else 30)
            }.sortedByDescending { it.width.toLong() * it.height }
            val fixed = (get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES) ?: arrayOf())
                .filter { it.lower == it.upper }.map { it.upper }.distinct().sorted()
            val caps = get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES) ?: intArrayOf()
            val isoRange = get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE)
            val active = get(CameraCharacteristics.SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE)?.width() ?: 0
            return CameraModes(sizes, fixed, get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90,
                get(CameraCharacteristics.LENS_FACING) == CameraMetadata.LENS_FACING_FRONT,
                caps.contains(CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR),
                isoRange?.lower ?: 100, isoRange?.upper ?: 100, active,
                (get(CameraCharacteristics.LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION) ?: intArrayOf())
                    .contains(CameraMetadata.LENS_OPTICAL_STABILIZATION_MODE_ON),
                (get(CameraCharacteristics.SENSOR_MAX_ANALOG_SENSITIVITY) ?: isoRange?.upper ?: 100)
                    .coerceIn(isoRange?.lower ?: 100, isoRange?.upper ?: 100),
                ISO_MARKS[Build.MODEL]?.get(cam.key)?.first ?: emptyList(),
                ISO_MARKS[Build.MODEL]?.get(cam.key)?.second ?: 0)
        }
    }
}

// ISO marks measured on a phone (dark frames, the noise a third stop at a time; Build.MODEL, then
// the lens's key): the ISOs where the noise in raw levels falls though the gain rises (a cleaner
// gain stage: cleaner than the step under it), and the ISO from which the noise against the light
// stops falling (above it, raising ISO only costs highlights: the same shadows brightened later)
val ISO_MARKS: Map<String, Map<String, Pair<List<Int>, Int>>> = mapOf(
    "Pixel 9 Pro XL" to mapOf(
        "0" to (listOf(50, 200) to 0),   // (main: still improving at 1250)
        "0/4" to (listOf(80) to 640),
        "0/6" to (emptyList<Int>() to 250),
        "0/3" to (listOf(80) to 800),
        "1" to (listOf(80) to 800),
        "1/7" to (listOf(80) to 800)))   // ("0/5", 2x: its own mode, irregular)

// The frames' codecs (native: RecordOptions.codec), with their bits a pixel at 10 bits, about (null: uncompressed)
class Codec(val label: String, val bitsPerPixel: Double?)
// (LJ92 fine and small: lossless LJ92 through a curve of steps of half the noise and of the noise;
// their bits between a dark scene's, ~ lossless and -19%, and a lit one's, -34% and -50%)
// The first start's settings, where they aren't the lists' first (auto) or off: 24 fps, the shutter
// 180°, sound on, focus AF-S, the magnifier Android's, the rotation locked in landscape (the phone's
// top to the left)
object Defaults {
    const val FPS = 24           // (else the nearest under it the camera offers)
    const val SHUTTER = 0        // (SHUTTERS: 180°; ISO auto, the shutter's own)
    const val SOUND = true
    const val FOCUS = 1          // (AF-C, AF-S, MF)
    const val MAGNIFIER = 1      // (Assist.MAGNIFIERS: RAW, Android)
    const val TURN_LOCK = true
    const val TURN_LOCKED = 90   // (the controls' turn: 0 portrait, 90 landscape, -90 the other way)
}

val CODECS = listOf(Codec("uncompressed", null), Codec("LJ92 lossless", 4.5), Codec("LJ92 fine", 3.6), Codec("LJ92 small", 3.0))

val ISOS = listOf(25, 32, 40, 50, 64, 80, 100, 125, 160, 200, 250, 320, 400, 500, 640, 800, 1000, 1250, 1600, 2000, 2500,
    3200, 4000, 5000, 6400, 8000, 10000, 12800, 16000)

// Shutter choices: (label, ns; 0: half the frame, 180 degrees)
val SHUTTERS = listOf("180°" to 0L) + listOf(24, 25, 30, 40, 48, 50, 60, 80, 100, 120, 125, 160, 200, 250, 320, 400, 500, 640, 800,
    1000, 1250, 1600, 2000, 4000, 8000).map { "1/$it" to 1_000_000_000L / it }

// White balance: the camera's auto and presets (CONTROL_AWB_MODE); Manual, a white set in its panel
// (measured off something white, or by its gains, or temperature and tint)
class WhiteBalanceChoice(val label: String, val awbMode: Int)

val WBS = listOf(WhiteBalanceChoice("Auto", 1), WhiteBalanceChoice("Manual", 0), WhiteBalanceChoice("Daylight", 5),
    WhiteBalanceChoice("Cloudy", 6), WhiteBalanceChoice("Shade", 8), WhiteBalanceChoice("Twilight", 7),
    WhiteBalanceChoice("Tungsten", 2), WhiteBalanceChoice("Fluorescent", 3), WhiteBalanceChoice("Warm fluor.", 4))
const val WB_MANUAL = 1

// The inputs taken as an external microphone (Bluetooth's not: its sound is a call's, 16 kHz)
val EXTERNAL_MICS = setOf(android.media.AudioDeviceInfo.TYPE_USB_DEVICE, android.media.AudioDeviceInfo.TYPE_USB_HEADSET,
    android.media.AudioDeviceInfo.TYPE_USB_ACCESSORY, android.media.AudioDeviceInfo.TYPE_WIRED_HEADSET,
    android.media.AudioDeviceInfo.TYPE_LINE_ANALOG, android.media.AudioDeviceInfo.TYPE_LINE_DIGITAL)
