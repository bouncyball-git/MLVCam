// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

package org.mlvcam.app

import android.content.Context
import android.os.PowerManager
import android.os.SystemClock
import java.io.File

// What an app may know of the phone's load, for the info panel. Android keeps the whole phone's
// CPU load (/proc/stat), the GPU's (Mali's utilization) and the TPU from apps; what's left: the
// app's own CPU time (of all the cores), each CPU cluster's clock, the GPU's clock and the
// thermal state (its status, and the headroom: 100% where Android throttles hard). Sampled at most
// once a second, only when asked (the panel open); what can't be read is left out.
class Load(context: Context) {
    private val power = context.getSystemService(Context.POWER_SERVICE) as PowerManager
    private val cores = Runtime.getRuntime().availableProcessors()
    // (the clusters: little, mid, big; by their policies)
    private val policies = (File("/sys/devices/system/cpu/cpufreq").listFiles() ?: emptyArray())
        .filter { it.name.startsWith("policy") }.sortedBy { it.name.removePrefix("policy").toIntOrNull() ?: 0 }
    private val gpuDir = File("/sys/class/misc/mali0/device")
    private val gpuMax by lazy { read(File(gpuDir, "available_frequencies"))?.split(' ')?.mapNotNull { it.toLongOrNull() }?.maxOrNull() }

    private var lastAt = 0L
    private var lastCpu = 0L
    private var lastHeadroomAt = 0L
    var appCpu = -1f; private set           // (%, of all the cores; -1: not yet)
    var clocksGHz: List<Float> = emptyList(); private set
    var gpuMHz = -1; private set
    var gpuMaxMHz = -1; private set
    var thermal = -1; private set           // (PowerManager.THERMAL_STATUS_*)
    var headroom = Float.NaN; private set   // (%)

    fun sample() {
        val now = SystemClock.elapsedRealtime()
        if (lastAt != 0L && now - lastAt < 1000) return
        val cpu = android.os.Process.getElapsedCpuTime()
        if (lastAt != 0L) appCpu = (cpu - lastCpu) * 100f / ((now - lastAt) * cores)
        lastAt = now
        lastCpu = cpu
        clocksGHz = policies.mapNotNull { read(File(it, "scaling_cur_freq"))?.toLongOrNull()?.let { k -> k / 1e6f } }
        gpuMHz = read(File(gpuDir, "cur_freq"))?.toLongOrNull()?.let { (it / 1000).toInt() } ?: -1
        gpuMaxMHz = gpuMax?.let { (it / 1000).toInt() } ?: -1
        thermal = power.currentThermalStatus
        // (Android answers the headroom at most once a second, else NaN: every 2 s)
        if (android.os.Build.VERSION.SDK_INT >= 30 && now - lastHeadroomAt >= 2000) {
            lastHeadroomAt = now
            val h = power.getThermalHeadroom(0)
            if (!h.isNaN()) headroom = h * 100
        }
    }

    // (again from nothing: the CPU's share over a fresh second)
    fun reset() { lastAt = 0L; appCpu = -1f }

    private fun read(f: File) = runCatching { f.readText().trim() }.getOrNull()?.takeIf { it.isNotEmpty() }

    companion object {
        fun thermalName(s: Int) = when (s) {
            PowerManager.THERMAL_STATUS_NONE -> "cool"
            PowerManager.THERMAL_STATUS_LIGHT -> "warm"
            PowerManager.THERMAL_STATUS_MODERATE -> "hot"
            PowerManager.THERMAL_STATUS_SEVERE -> "throttling"
            PowerManager.THERMAL_STATUS_CRITICAL -> "critical"
            PowerManager.THERMAL_STATUS_EMERGENCY, PowerManager.THERMAL_STATUS_SHUTDOWN -> "shutting down"
            else -> "?"
        }
    }
}
