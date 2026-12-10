// The camera's sounds: focus found (or not), a still, a recording's start and stop, Manual WB's
// white measured. Android's own camera sounds (MediaActionSound: the focus beep, the shutter, the
// video start and stop) and two of ours made here (a chime for the white, a low double tock for
// focus not found), short tones in an AudioTrack. None with the sounds off (the sound panel), and
// none with the phone on silent or vibrate, but a still's shutter where the law asks for it
// (Japan, Korea: MediaActionSound.mustPlayShutterSound). The caller keeps them out of recordings.
//
// SPDX-License-Identifier: GPL-2.0-or-later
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
        for (s in listOf(MediaActionSound.FOCUS_COMPLETE, MediaActionSound.SHUTTER_CLICK,
                MediaActionSound.START_VIDEO_RECORDING, MediaActionSound.STOP_VIDEO_RECORDING)) load(s)
    }
    // ours: (frequency Hz, start s, length s) notes, made once
    private val chime by lazy { track(listOf(Triple(1318.5, 0.0, 0.16), Triple(1760.0, 0.09, 0.28))) }
    private val tock by lazy { track(listOf(Triple(330.0, 0.0, 0.07), Triple(330.0, 0.12, 0.07))) }

    private val allowed get() = on && audio.ringerMode == AudioManager.RINGER_MODE_NORMAL

    fun focused() { if (allowed) sounds.play(MediaActionSound.FOCUS_COMPLETE) }
    fun focusFailed() { if (allowed) play(tock) }
    fun white() { if (allowed) play(chime) }
    fun recordStart() { if (allowed) sounds.play(MediaActionSound.START_VIDEO_RECORDING) }
    fun recordStop() { if (allowed) sounds.play(MediaActionSound.STOP_VIDEO_RECORDING) }

    // `recording`: then only where the law asks for it (into the recording's sound, there)
    fun shutter(recording: Boolean) {
        if (mustShutter() || (allowed && !recording)) sounds.play(MediaActionSound.SHUTTER_CLICK)
    }

    private fun mustShutter() = Build.VERSION.SDK_INT >= 33 && MediaActionSound.mustPlayShutterSound()

    fun release() {
        sounds.release()
        for (t in listOf(chime, tock)) runCatching { t.release() }
    }

    private fun play(t: AudioTrack) {
        runCatching {
            if (t.playState == AudioTrack.PLAYSTATE_PLAYING) t.stop()
            t.reloadStaticData()
            t.play()
        }
    }

    // Sine notes, each with a quick rise and a ringing fall, mixed; a static track of them
    private fun track(notes: List<Triple<Double, Double, Double>>): AudioTrack {
        val rate = 48000
        val total = notes.maxOf { it.second + it.third }
        val pcm = ShortArray((total * rate).toInt() + 1)
        val mix = FloatArray(pcm.size)
        for ((f, at, len) in notes) {
            val n0 = (at * rate).toInt()
            val n = (len * rate).toInt()
            for (i in 0 until n) {
                val t = i.toDouble() / rate
                val env = min(1.0, t / 0.004) * exp(-t * 5.0 / len)
                mix[min(n0 + i, mix.size - 1)] += (sin(2 * PI * f * t) * env).toFloat()
            }
        }
        for (i in pcm.indices) pcm[i] = (mix[i].coerceIn(-1f, 1f) * 0.35f * Short.MAX_VALUE).toInt().toShort()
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
