// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The recordings and stills: DCIM/MLVCam on the phone, on any drive mounted as a path and on the
// USB drive granted through the document picker (MainActivity's), newest first; each one's first
// frame, small (kept in the app's cache), and its deletion with its other files (.M00, .M01...).
package org.mlvcam.app

import android.content.Context
import android.content.Intent
import android.graphics.Bitmap
import android.graphics.ImageDecoder
import android.media.MediaScannerConnection
import android.net.Uri
import android.os.Build
import android.os.Environment
import android.os.storage.StorageManager
import android.provider.DocumentsContract
import java.io.File
import java.util.Locale

object Library {
    // a file by path (its parts: the .MLV and its .M00...), or a drive's documents (its tree)
    class Item(val name: String, val where: String, val bytes: Long, val modified: Long,
               val files: List<File> = emptyList(), val tree: Uri? = null, val docs: List<Uri> = emptyList()) {
        val isMlv get() = name.uppercase(Locale.US).endsWith(".MLV")
        val key get() = "${where}_${name}_${bytes}_$modified".replace(Regex("[^A-Za-z0-9._-]"), "_")
    }

    // What a thumbnail says besides its picture
    class Facts(val width: Int, val height: Int, val frames: Int = 0, val fps: Double = 0.0, val sound: Boolean = false,
                val codec: Int = -1, val version: Int = 0)   // (version: MLV's × 10, 21 for 2.1; 0 unknown)
    class Thumb(val bitmap: Bitmap?, val facts: Facts?)

    fun scan(context: Context): List<Item> {
        @Suppress("DEPRECATION")
        val roots = mutableListOf("phone" to Environment.getExternalStorageDirectory())
        if (Build.VERSION.SDK_INT >= 30)
            for (v in context.getSystemService(StorageManager::class.java).storageVolumes) {
                val dir = v.directory ?: continue
                if (v.isRemovable && v.state == Environment.MEDIA_MOUNTED) roots.add(v.getDescription(context) to dir)
            }
        val found = mutableListOf<Item>()
        for ((where, root) in roots) {
            val files = File(root, "DCIM/MLVCam").listFiles() ?: continue
            for (f in files) {
                when (f.extension.uppercase(Locale.US)) {
                    "MLV" -> {
                        val parts = files.filter { it.nameWithoutExtension == f.nameWithoutExtension && isPart(it.name) }
                        found.add(Item(f.name, where, parts.sumOf { it.length() }, f.lastModified(), files = parts))
                    }
                    "DNG" -> found.add(Item(f.name, where, f.length(), f.lastModified(), files = listOf(f)))
                }
            }
        }
        // the USB drive granted through the document picker, when it's plugged in
        context.getSharedPreferences("mlvcam", Context.MODE_PRIVATE).getString("driveTree", null)?.let { Uri.parse(it) }
            ?.takeIf { !DocumentsContract.getTreeDocumentId(it).startsWith("primary:") }?.let { tree ->
                val drive = Drive(context.contentResolver, tree)
                val label = drive.label() ?: return@let
                val docs = drive.files()
                for (d in docs) {
                    val base = d.name.substringBeforeLast('.')
                    when (d.name.substringAfterLast('.', "").uppercase(Locale.US)) {
                        "MLV" -> {
                            val parts = docs.filter { it.name.substringBeforeLast('.') == base && isPart(it.name) }
                            found.add(Item(d.name, label, parts.sumOf { it.bytes }, d.modified, tree = tree, docs = parts.map { it.uri }))
                        }
                        "DNG" -> found.add(Item(d.name, label, d.bytes, d.modified, tree = tree, docs = listOf(d.uri)))
                    }
                }
            }
        return found.sortedByDescending { it.modified }
    }

    // (a recording's parts: NAME.MLV, NAME.M00 ... NAME.M99)
    private fun isPart(name: String) = name.substringAfterLast('.', "").uppercase(Locale.US).let { it == "MLV" || Regex("M\\d\\d").matches(it) }

    // The player for it
    // (`filter`: the browser's, 0 all, 1 videos, 2 stills: the player's clip before and after among those)
    fun playIntent(context: Context, item: Item, filter: Int = 0): Intent {
        val i = Intent(context, PlayerActivity::class.java).putExtra("filter", filter)
        val main = item.files.firstOrNull { it.name == item.name }
        if (main != null) i.putExtra("path", main.absolutePath)
        else i.putExtra("name", item.name).putExtra("tree", item.tree.toString()).putExtra("doc", item.docs.first().toString())
        return i
    }

    // Its first frame, its longer side at most `side`: from the cache, else made (slow: off the UI thread)
    fun thumb(context: Context, item: Item, side: Int): Thumb {
        val dir = File(context.cacheDir, "thumbs").apply { mkdirs() }
        val png = File(dir, item.key + ".png")
        val txt = File(dir, item.key + ".txt")
        if (png.exists() && txt.exists()) {
            // (an older cache's, without the version, or a damaged one: made again)
            runCatching {
                val b = android.graphics.BitmapFactory.decodeFile(png.path)
                val f = txt.readText().trim().split(' ')
                if (b != null && f.size >= 7)
                    return Thumb(b, Facts(f[0].toInt(), f[1].toInt(), f[2].toInt(), f[3].toDouble(), f[4] == "1", f[5].toInt(), f[6].toInt()))
            }
        }
        val made = try {
            if (item.isMlv) mlvThumb(context, item, side) else dngThumb(context, item, side)
        } catch (e: Exception) {
            null
        } ?: return Thumb(null, null)
        // (each written whole, then renamed: one cut short, the browser closed meanwhile, not taken)
        try {
            val pngPart = File(dir, png.name + ".part")
            pngPart.outputStream().use { made.bitmap!!.compress(Bitmap.CompressFormat.PNG, 100, it) }
            val f = made.facts!!
            val txtPart = File(dir, txt.name + ".part")
            txtPart.writeText("${f.width} ${f.height} ${f.frames} ${f.fps} ${if (f.sound) 1 else 0} ${f.codec} ${f.version}")
            if (!pngPart.renameTo(png) || !txtPart.renameTo(txt)) png.delete()
        } catch (_: Exception) {
        }
        return made
    }

    private fun mlvThumb(context: Context, item: Item, side: Int): Thumb? {
        val main = item.files.firstOrNull { it.name == item.name }
        val a = if (main != null) Native.mlvThumb(main.absolutePath, null, side)
                else Native.mlvThumb(item.name, Drive(context.contentResolver, item.tree!!).reader(), side)
        a ?: return null
        val w = a[0]
        val h = a[1]
        if (w <= 0 || h <= 0) return null
        val b = Bitmap.createBitmap(a, 9, w, w, h, Bitmap.Config.ARGB_8888)
        return Thumb(b, Facts(a[5], a[6], a[2], a[3] / 1000.0, a[4] != 0, a[7], a[8]))
    }

    private fun dngThumb(context: Context, item: Item, side: Int): Thumb? {
        val src = item.files.firstOrNull()?.let { ImageDecoder.createSource(it) }
            ?: ImageDecoder.createSource(context.contentResolver, item.docs.first())
        var w = 0
        var h = 0
        val b = ImageDecoder.decodeBitmap(src) { d, info, _ ->
            w = info.size.width
            h = info.size.height
            val k = maxOf(1, maxOf(w, h) / side)
            d.setTargetSampleSize(k)
            d.allocator = ImageDecoder.ALLOCATOR_SOFTWARE
        }
        return Thumb(b, Facts(w, h))
    }

    // Deletes it and its other parts; false: some left
    fun delete(context: Context, item: Item): Boolean {
        var ok = true
        for (f in item.files) if (f.exists() && !f.delete()) ok = false
        if (item.files.isNotEmpty()) MediaScannerConnection.scanFile(context, item.files.map { it.absolutePath }.toTypedArray(), null, null)
        for (d in item.docs) try {
            if (!DocumentsContract.deleteDocument(context.contentResolver, d)) ok = false
        } catch (_: Exception) {
            ok = false
        }
        File(File(context.cacheDir, "thumbs"), item.key + ".png").delete()
        File(File(context.cacheDir, "thumbs"), item.key + ".txt").delete()
        return ok
    }
}
