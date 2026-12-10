// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The camera's sounds: focus found (or not), a still, a recording's start and stop. Android's own
// camera sounds (MediaActionSound: the shutter, the video start and stop) and two of ours made
// here, short tones in an AudioTrack: focus found as a stills camera says it (two quick high
// piezo pips), focus not found a low double tock. None with the sounds off (the sound panel), and
// none with the phone on silent or vibrate, but a still's shutter where the law asks for it
// (Japan, Korea: MediaActionSound.mustPlayShutterSound). The caller keeps them out of recordings.
package org.mlvcam.app

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioTrack
import android.media.MediaActionSound
import android.os.Build
import kotlin.math.PI
import kotlin.math.exp
import kotlin.math.min
import kotlin.math.sin

class Beeps(context: Context) {
    var on = true
    private val audio = context.getSystemService(Context.AUDIO_SERVICE) as AudioManager
    private val sounds = MediaActionSound().apply {
        for (s in listOf(MediaActionSound.SHUTTER_CLICK, MediaActionSound.START_VIDEO_RECORDING,
                MediaActionSound.STOP_VIDEO_RECORDING)) load(s)
    }
    // ours, made once: a piezo's pips (flat, a square-ish tone) and a ringing tock
    // (the pips quieter than Android's record start and stop sounds, -30 and -24 dBFS while they
    // sound: -39.5, at 2.9 kHz the ear's keenest; the tock's low pitch the phone's speaker gives
    // softer, so more)
    private val pipsMade = lazy { track(listOf(Note(2900.0, 0.0, 0.055, true), Note(2900.0, 0.1, 0.055, true)), 0.02f) }
    private val tockMade = lazy { track(listOf(Note(330.0, 0.0, 0.07), Note(330.0, 0.12, 0.07)), 0.35f) }

    private val pips by pipsMade
    private val tock by tockMade
    private var released = false

    private class Note(val hz: Double, val at: Double, val length: Double, val piezo: Boolean = false)

    private val allowed get() = !released && on && audio.ringerMode == AudioManager.RINGER_MODE_NORMAL

    fun focused() { if (allowed) play(pips) }
    fun focusFailed() { if (allowed) play(tock) }
    fun recordStart() { if (allowed) sounds.play(MediaActionSound.START_VIDEO_RECORDING) }
    fun recordStop() { if (allowed) sounds.play(MediaActionSound.STOP_VIDEO_RECORDING) }

    // `recording`: then only where the law asks for it (into the recording's sound, there)
    fun shutter(recording: Boolean) {
        if (!released && (mustShutter() || (allowed && !recording))) sounds.play(MediaActionSound.SHUTTER_CLICK)
    }

    private fun mustShutter() = Build.VERSION.SDK_INT >= 33 && MediaActionSound.mustPlayShutterSound()

    // (a sound asked after it, as a stop's delayed one: none)
    fun release() {
        released = true
        sounds.release()
        for (t in listOf(pipsMade, tockMade)) if (t.isInitialized()) runCatching { t.value.release() }
    }

    private fun play(t: AudioTrack) {
        runCatching {
            if (t.playState == AudioTrack.PLAYSTATE_PLAYING) t.stop()
            t.reloadStaticData()
            t.play()
        }
    }

    // Notes mixed, at `level` of full scale; a static track of them. A piezo's: flat, its odd
    // harmonics (a softened square), 3 ms in and out; else a sine with a quick rise, ringing away
    private fun track(notes: List<Note>, level: Float): AudioTrack {
        val rate = 48000
        val total = notes.maxOf { it.at + it.length }
        val pcm = ShortArray((total * rate).toInt() + 1)
        val mix = FloatArray(pcm.size)
        for (note in notes) {
            val n0 = (note.at * rate).toInt()
            val n = (note.length * rate).toInt()
            for (i in 0 until n) {
                val t = i.toDouble() / rate
                val w = 2 * PI * note.hz * t
                val v = if (note.piezo) {
                    val edge = min(1.0, min(t, note.length - t) / 0.003)
                    (sin(w) + sin(3 * w) / 3 + sin(5 * w) / 5 * 0.5) * 0.75 * edge
                } else {
                    sin(w) * min(1.0, t / 0.004) * exp(-t * 5.0 / note.length)
                }
                mix[min(n0 + i, mix.size - 1)] += v.toFloat()
            }
        }
        for (i in pcm.indices) pcm[i] = (mix[i].coerceIn(-1f, 1f) * level * Short.MAX_VALUE).toInt().toShort()
        return AudioTrack.Builder()
            .setAudioAttributes(AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_ASSISTANCE_SONIFICATION)
                .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION).build())
            .setAudioFormat(AudioFormat.Builder().setEncoding(AudioFormat.ENCODING_PCM_16BIT).setSampleRate(rate)
                .setChannelMask(AudioFormat.CHANNEL_OUT_MONO).build())
            .setTransferMode(AudioTrack.MODE_STATIC)
            .setBufferSizeInBytes(pcm.size * 2)
            .build().apply { write(pcm, 0, pcm.size) }
    }
}
