// The recordings and stills: DCIM/MLVCam on the phone, on any drive mounted as a path and on the
// USB drive granted through the document picker (MainActivity's), newest first; one opens in the
// player.
//
// SPDX-License-Identifier: GPL-2.0-or-later
package org.mlvcam.app

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.storage.StorageManager
import android.provider.DocumentsContract
import android.view.WindowInsets
import android.widget.ArrayAdapter
import android.widget.ListView
import android.widget.TextView
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

class FilesActivity : Activity() {
    // a file by path, or a drive's document (its tree and the document)
    private class Item(val name: String, val where: String, val bytes: Long, val modified: Long, val file: File? = null,
                       val tree: Uri? = null, val doc: Uri? = null) {
        val isMlv get() = name.uppercase(Locale.US).endsWith(".MLV")
        override fun toString(): String {
            val date = SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.US).format(Date(modified))
            val size = if (bytes >= 1e9) String.format(Locale.US, "%.2f GB", bytes / 1e9) else String.format(Locale.US, "%.0f MB", bytes / 1e6)
            return "$name\n${if (isMlv) "video" else "still"} · $size · $date · $where"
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
            val i = Intent(this, PlayerActivity::class.java)
            if (it.file != null) i.putExtra("path", it.file.absolutePath)
            else i.putExtra("name", it.name).putExtra("tree", it.tree.toString()).putExtra("doc", it.doc.toString())
            startActivity(i)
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
        val empty = TextView(this).apply { text = "No recordings or stills in DCIM/MLVCam."; setPadding(40, 160, 40, 40) }
        root.addView(list)
        root.addView(empty)
        list.emptyView = empty
        setContentView(root)
    }

    override fun onResume() {
        super.onResume()
        Thread {   // (a drive's documents: slow-ish)
            val found = scan()
            runOnUiThread {
                items = found
                list.adapter = ArrayAdapter(this, android.R.layout.simple_list_item_1, items)
            }
        }.start()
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
            val files = File(root, "DCIM/MLVCam").listFiles() ?: continue
            for (f in files) {
                val ext = f.extension.uppercase(Locale.US)
                if (ext == "MLV") {
                    // (with its .M00, .M01...)
                    val bytes = files.filter { it.nameWithoutExtension == f.nameWithoutExtension }.sumOf { it.length() }
                    found.add(Item(f.name, where, bytes, f.lastModified(), file = f))
                } else if (ext == "DNG") {
                    found.add(Item(f.name, where, f.length(), f.lastModified(), file = f))
                }
            }
        }
        // the USB drive granted through the document picker, when it's plugged in
        getSharedPreferences("mlvcam", Context.MODE_PRIVATE).getString("driveTree", null)?.let { Uri.parse(it) }
            ?.takeIf { !DocumentsContract.getTreeDocumentId(it).startsWith("primary:") }?.let { tree ->
                val drive = Drive(contentResolver, tree)
                val label = drive.label() ?: return@let
                val docs = drive.files()
                for (d in docs) {
                    val base = d.name.substringBeforeLast('.')
                    when (d.name.substringAfterLast('.', "").uppercase(Locale.US)) {
                        "MLV" -> found.add(Item(d.name, label, docs.filter { it.name.substringBeforeLast('.') == base }.sumOf { it.bytes },
                            d.modified, tree = tree, doc = d.uri))
                        "DNG" -> found.add(Item(d.name, label, d.bytes, d.modified, tree = tree, doc = d.uri))
                    }
                }
            }
        return found.sortedByDescending { it.modified }
    }
}
