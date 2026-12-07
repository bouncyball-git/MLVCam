// The recordings and stills: DCIM/mlvrec on the phone and on any drive mounted as a path, newest
// first; one opens in the player.
//
// SPDX-License-Identifier: GPL-2.0-or-later
package org.mlvrec.app

import android.app.Activity
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.storage.StorageManager
import android.view.WindowInsets
import android.widget.ArrayAdapter
import android.widget.ListView
import android.widget.TextView
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

class FilesActivity : Activity() {
    private class Item(val file: File, val where: String, val bytes: Long) {
        val isMlv get() = file.extension.equals("MLV", true)
        override fun toString(): String {
            val date = SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.US).format(Date(file.lastModified()))
            val size = if (bytes >= 1e9) String.format(Locale.US, "%.2f GB", bytes / 1e9) else String.format(Locale.US, "%.0f MB", bytes / 1e6)
            return "${file.name}\n${if (isMlv) "video" else "still"} · $size · $date · $where"
        }
    }

    private lateinit var list: ListView
    private var items = listOf<Item>()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        list = ListView(this)
        list.setBackgroundColor(0xFF000000.toInt())
        list.setOnItemClickListener { _, _, pos, _ ->
            val it = items.getOrNull(pos) ?: return@setOnItemClickListener
            startActivity(Intent(this, PlayerActivity::class.java).putExtra("path", it.file.absolutePath))
        }
        list.setOnApplyWindowInsetsListener { v, insets ->
            if (Build.VERSION.SDK_INT >= 30) {
                val b = insets.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                v.setPadding(b.left, b.top, b.right, b.bottom)
            }
            insets
        }
        list.clipToPadding = false
        val root = android.widget.FrameLayout(this)
        val empty = TextView(this).apply { text = "No recordings or stills in DCIM/mlvrec."; setPadding(40, 160, 40, 40) }
        root.addView(list)
        root.addView(empty)
        list.emptyView = empty
        setContentView(root)
    }

    override fun onResume() {
        super.onResume()
        items = scan()
        list.adapter = ArrayAdapter(this, android.R.layout.simple_list_item_1, items)
    }

    private fun scan(): List<Item> {
        @Suppress("DEPRECATION")
        val roots = mutableListOf("phone" to Environment.getExternalStorageDirectory())
        if (Build.VERSION.SDK_INT >= 30)
            for (v in getSystemService(StorageManager::class.java).storageVolumes) {
                val dir = v.directory ?: continue
                if (v.isRemovable && v.state == Environment.MEDIA_MOUNTED) roots.add(v.getDescription(this) to dir)
            }
        val found = mutableListOf<Item>()
        for ((where, root) in roots) {
            val files = File(root, "DCIM/mlvrec").listFiles() ?: continue
            for (f in files) {
                val ext = f.extension.uppercase(Locale.US)
                if (ext == "MLV") {
                    // (with its .M00, .M01...)
                    val bytes = files.filter { it.nameWithoutExtension == f.nameWithoutExtension }.sumOf { it.length() }
                    found.add(Item(f, where, bytes))
                } else if (ext == "DNG") {
                    found.add(Item(f, where, f.length()))
                }
            }
        }
        return found.sortedByDescending { it.file.lastModified() }
    }
}
