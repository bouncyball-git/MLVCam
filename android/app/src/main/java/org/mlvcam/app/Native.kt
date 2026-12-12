// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The native camera and recorder (libmlvcam_jni: src/main/cpp/jni.cpp).
package org.mlvcam.app

import android.view.Surface

object Native {
    init {
        System.loadLibrary("mlvcam_jni")
    }

    // physicalId: one of the camera's lenses (its streams from it alone), "": the camera as listed
    @JvmStatic external fun open(id: String, physicalId: String, make: String, model: String, fps: Int, rawWidth: Int, rawHeight: Int, preview: Surface?): Boolean
    // The camera idle (no RAW frames; a small stream, the microphone kept): open() of it again resumes
    @JvmStatic external fun standby()
    @JvmStatic external fun close()
    @JvmStatic external fun startRecording(path: String, cropWidth: Int, cropHeight: Int, shiftX: Int, shiftY: Int, bin: Int, codec: Int, nativeMeta: Boolean,
                                           ringMb: Int, splitBytes: Long, opener: FileOpener?): Boolean
    // {width, height, x, y, bin} of a recording of this crop (0: as large as it goes), its centre moved
    // (raw pixels; kept inside the frame) and binning; bin 0: no camera, -1: the camera busy a
    // moment (ask again)
    @JvmStatic external fun recordArea(cropWidth: Int, cropHeight: Int, shiftX: Int, shiftY: Int, bin: Int): IntArray
    @JvmStatic external fun stopRecording(): Boolean
    // (opener: the files made through it, by the path's names: a USB drive's)
    @JvmStatic external fun takeStill(path: String, lossless: Boolean, opener: FileOpener?): Boolean
    // mode 0 auto, 1 locked, 2 manual (iso, exposureNs: 0 half the frame); kept for the next open
    @JvmStatic external fun setExposure(mode: Int, iso: Int, exposureNs: Long): Boolean
    // focus: mode 0 AF-C, 1 AF-S, 2 MF (diopters); the point (fractions of the frame as the sensor
    // sees it; negative: the whole frame); trigger: AF-S focuses now. Kept for the next open.
    @JvmStatic external fun setFocus(mode: Int, diopters: Float, x: Float, y: Float, trigger: Boolean): Boolean
    // the open lens's {autofocus 0/1, closest (diopters; 0 fixed focus), hyperfocal, calibration 0-2}
    @JvmStatic external fun focusInfo(): FloatArray
    // the preview magnified (1: whole) about a point (fractions of the frame as the sensor sees it);
    // raw: from the raw frames (takeRawWindow), else Android's (the camera's crop region, its
    // processed picture); the recording stays whole; the factor applied (0: failed)
    // focusScale: the focus region's growth while magnified (its box kept the size it has without)
    @JvmStatic external fun setMagnify(factor: Float, x: Float, y: Float, raw: Boolean, focusScale: Float): Float
    // the magnifier's latest raw window, if newer than `seen`: its values (16 bits: black off,
    // white-balanced, of the range / 4; R at its corner) into `buffer`, info {w, h, x, y, frame
    // width, frame height} (its place in the raw frame, and that frame's size), the colour matrix (row by row) into `matrix`; its number, or 0
    @JvmStatic external fun takeRawWindow(seen: Int, buffer: java.nio.ByteBuffer, info: IntArray, matrix: FloatArray): Int
    // the microphone on or off (kept for the next open); false: lastError()
    @JvmStatic external fun setSound(on: Boolean): Boolean
    @JvmStatic external fun setStabilization(on: Boolean): Boolean   // (the lens's OIS)
    @JvmStatic external fun sessionStart(): Long
    @JvmStatic external fun setSoundMode(processed: Boolean, gainDb: Float): Boolean   // (unprocessed or Google's; our gain)
    // (AWB mode 1 auto, 2-8 presets; kelvin > 0: a temperature; else neutralR, neutralB > 0: a neutral measured)
    @JvmStatic external fun setWhiteBalance(awbMode: Int, kelvin: Int, tint: Int, neutralR: Float, neutralB: Float): Boolean
    // the white of a box (side: a fraction of the frame's height; centred on x, y: the raw frame's
    // fractions), the lens's colour shading undone: {R/G, 1, B/G, K, tint}; empty: none (lastError())
    @JvmStatic external fun measureWhite(size: Float, x: Float, y: Float): FloatArray
    // the open lens's neutral at a temperature and tint {R/G, 1, B/G}; a neutral's {K, tint}; empty: none
    @JvmStatic external fun wbNeutral(kelvin: Float, tint: Float): FloatArray
    @JvmStatic external fun wbTemperature(r: Float, b: Float): FloatArray
    // the microphone: an AudioDeviceInfo id (0: Android's choice); not while recording
    @JvmStatic external fun setMicrophone(deviceId: Int): Boolean
    @JvmStatic external fun setSoundBits(bits: Int)   // (16 or 24: the next recording's)
    @JvmStatic external fun setDeviceRotation(degrees: Int)
    // the exposure aids and scopes from the raw frames (Assist's what, or'ed; 0: none), the
    // waveform's across (0: the raw frame's x, 1: its y; reversed: the other way), middle grey
    // (stops under the clip: the vectorscope's exposure)
    @JvmStatic external fun setScopes(what: Int, axis: Int, reversed: Boolean, grey: Float)
    // the latest overlay / scope if newer than `seen` (their number; 0: nothing new)
    @JvmStatic external fun takeScopeOverlay(seen: Int, buffer: java.nio.ByteBuffer, info: IntArray): Int
    @JvmStatic external fun takeScopeData(seen: Int, data: IntArray, info: IntArray): Int

    // playback: open gives a player's id (0: failed, lastError()), the calls after it take it
    // (each player screen its own player); close ends it. `opener`: a drive's (each file by name,
    // to read), else null: by path
    // (display: the screen the pictures are for: 0 as it is (sRGB, the clip white), 1 an sRGB
    // screen, 2 a wide-colour one (P3), 3 an HDR one (HLG); greyStops: middle grey under the clip)
    @JvmStatic external fun playerOpen(path: String, opener: FileOpener?, display: Int, greyStops: Float): Int
    @JvmStatic external fun playerClose(id: Int)
    // a recording's first frame, small, and what it is (the file browser's; any thread):
    // {width, height, frames, fps × 1000, sound, raw width, raw height, codec, MLV version × 10} then ARGB pixels
    @JvmStatic external fun mlvThumb(path: String, opener: FileOpener?, maxSide: Int, display: Int, greyStops: Float): IntArray?
    @JvmStatic external fun stillThumb(path: String, opener: FileOpener?, maxSide: Int, display: Int, greyStops: Float): IntArray?
    // {width, height, bits, frames, pictureWidth, pictureHeight, fps, sound}
    @JvmStatic external fun playerInfo(id: Int): DoubleArray
    // MLVCam's own DNG still, developed as the player's frames (null: not one of ours, or
    // unreadable): {width, height} of its picture at full size, upright, its id; then stillRender
    // (the id) into a bitmap of that size for the screen `display` (playerOpen's: 1 sRGB, ARGB_8888;
    // 2 P3, 3 HLG, RGBA_1010102), as often as the look changes (middle grey
    // `greyStops` under the clip; the look's exposure, contrast, saturation, vibrance as
    // playerLook's); stillClose when done. `opener`: a drive's.
    @JvmStatic external fun stillOpen(path: String, opener: FileOpener?): IntArray?
    // grade: the wheels' and tones' (LookPanel.grade's 16: lift, gamma's power, gain, offset, each R, G, B;
    // blacks, whites, shadows, highlights; null: none)
    @JvmStatic external fun stillRender(id: Int, bitmap: android.graphics.Bitmap, display: Int, greyStops: Float, exposure: Float, contrast: Float,
                                        saturation: Float, vibrance: Float, grade: FloatArray?): Boolean
    @JvmStatic external fun stillClose(id: Int)
    // the still's scopes (`what`: scope's; `look`: the picture's values with the look, else the
    // raw's) into data and info as playerTakeScopes; false: none
    @JvmStatic external fun stillScopes(id: Int, what: Int, display: Int, greyStops: Float, look: Boolean, exposure: Float, contrast: Float,
                                        saturation: Float, vibrance: Float, grade: FloatArray?, data: IntArray, info: IntArray): Boolean
    // A recording's or a still's information: lines "#Section" and "label\tvalue"
    @JvmStatic external fun fileInfo(path: String, opener: FileOpener?): String
    @JvmStatic external fun playerText(id: Int): String   // codec, camera and MLVI's version ("v2.0"), a line each
    @JvmStatic external fun playerSurface(id: Int, surface: Surface?)
    @JvmStatic external fun playerPlay(id: Int, on: Boolean)
    @JvmStatic external fun playerSeek(id: Int, frame: Int)
    @JvmStatic external fun playerStep(id: Int, delta: Int)
    // {frame shown, playing, frames shown a second, ms a frame's decoding, shown at full size}
    @JvmStatic external fun playerStatus(id: Int): DoubleArray
    // the scopes made of the frames (Assist's HISTOGRAM..VECTOR, or'ed; 0: none), middle grey; the
    // shown frame's, as takeScopeData's
    // `look`: the picture's values (its encoding, the look), not the raw's stops
    @JvmStatic external fun playerScopes(id: Int, what: Int, grey: Float, look: Boolean)
    @JvmStatic external fun playerTakeScopes(id: Int, seen: Int, data: IntArray, info: IntArray): Int
    // the sound: its volume (a gain: 1 as recorded, above 1 a boost) and mute; its peaks since the
    // last call, after the volume {channels (0: none), dBFS L, R, L clipped (1), R clipped}
    @JvmStatic external fun playerVolume(id: Int, gain: Float, muted: Boolean)
    // a look over the data: exposure (stops), contrast, saturation (1: none), vibrance (0: none)
    @JvmStatic external fun playerLook(id: Int, exposure: Float, contrast: Float, saturation: Float, vibrance: Float, grade: FloatArray?)
    @JvmStatic external fun playerPeaks(id: Int): DoubleArray
    @JvmStatic external fun soundMeter(): DoubleArray   // {channels, dB left, dB right}: peaks since the last call
    @JvmStatic external fun status(): DoubleArray
    @JvmStatic external fun lastStill(): String
    @JvmStatic external fun lastError(): String
}

// Native.status()'s numbers, by name
class Status(v: DoubleArray) {
    val open = v[0] != 0.0
    val recording = v[1] != 0.0
    val rawWidth = v[2].toInt()
    val rawHeight = v[3].toInt()
    val bits = v[4].toInt()
    val fps = v[5].toInt()
    val measuredFps = v[6]
    val iso = v[7].toInt()
    val exposureNs = v[8].toLong()
    val captured = v[9].toLong()
    val dropped = v[10].toLong()
    val written = v[11].toLong()
    val withoutMeta = v[12].toLong()
    val bytes = v[13].toLong()
    val ringUsed = v[14].toLong()
    val ringSize = v[15].toLong()
    val stagingUsed = v[16].toInt()
    val stagingSize = v[17].toInt()
    val encodeMs = v[18]
    val recordSeconds = v[19]
    val stillsPending = v[20].toInt()
    val soundChannels = v[21].toInt()   // 0: no microphone on
    val soundDb = v[22]                 // peak since the last status, dBFS
    val soundOverruns = v[23].toLong()  // times the microphone lost sound
    val soundFixed = v[24].toLong()     // sample frames of silence put in or of overlap left out
    val soundCorrections = v[25].toInt()
    val encoders = v[26].toInt()
    val failed = v[27] != 0.0   // the recording stopped by an error (lastError())
    val focusDiopters = v[28].toFloat()   // the lens's, lately (0: infinity)
    val afState = v[29].toInt()           // CONTROL_AF_STATE: 4 focused and locked, 5 not focused, locked
    val lensMoving = v[30] != 0.0
    val wbKelvin = v.getOrElse(31) { 0.0 }.toInt()   // the white balance's temperature, lately (0: unknown)
    val level = v.getOrElse(32) { 0.0 }              // the raw frames' mean over black, of white over black, lately
    // the recordings stopped and still being written: how many, their bytes left (about)
    val saving = v.getOrElse(33) { 0.0 }.toInt()
    val savingBytes = v.getOrElse(34) { 0.0 }
    val stillMs = v.getOrElse(35) { 0.0 }   // a still's encoding and writing, lately (0: none yet)
    // CONTROL_AE_STATE: 2 converged, 4 converged but dark ("flash required"), 1 searching
    val aeState = v.getOrElse(36) { 0.0 }.toInt()
}
