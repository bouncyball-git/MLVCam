// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// A USB drive's folder, granted once through the document picker. Android shows apps a USB drive
// only so, never as a path (an SD card it may): its files are made as documents, each opened as a
// descriptor the native writer writes to; the player lists and reads them the same way.
package org.mlvcam.app

import android.content.ContentResolver
import android.hardware.usb.UsbManager
import android.net.Uri
import android.provider.DocumentsContract
import android.provider.DocumentsContract.Document
import android.system.Os
import android.util.Log

// Native's file opener: a file by name, a detached descriptor or -1 (the writer's: a new file to
// read and write; the reader's: one there to read)
fun interface FileOpener {
    fun open(name: String): Int
}

class Drive(private val cr: ContentResolver, val tree: Uri) : FileOpener {
    private val rootId = DocumentsContract.getTreeDocumentId(tree)
    @Volatile private var folderId: String? = null   // (the writer thread's open() too)

    // The drive's name (its root's), or null if it isn't there
    fun label(): String? = try {
        cr.query(DocumentsContract.buildDocumentUriUsingTree(tree, rootId), arrayOf(Document.COLUMN_DISPLAY_NAME), null, null, null)
            ?.use { if (it.moveToFirst()) it.getString(0) ?: "USB drive" else null }
    } catch (e: Exception) {
        null
    }

    // The files' folder: DCIM/MLVCam when the drive's root was granted (as a camera's card), else
    // the folder granted; made if need be
    private fun folder(): String? {
        folderId?.let { return it }
        var id = rootId
        if (rootId.endsWith(":")) {
            for (name in listOf("DCIM", "MLVCam")) id = child(id, name) ?: return null
        }
        folderId = id
        return id
    }

    // A document of the folder by its name (none made), or null
    private fun find(parent: String, name: String, dir: Boolean): String? = try {
        val kids = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent)
        cr.query(kids, arrayOf(Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE), null, null, null)?.use {
            var found: String? = null
            while (found == null && it.moveToNext())
                if (it.getString(1) == name && (it.getString(2) == Document.MIME_TYPE_DIR) == dir) found = it.getString(0)
            found
        }
    } catch (e: Exception) {
        null
    }

    // The files' folder if it's there (none made)
    private fun existingFolder(): String? {
        if (!rootId.endsWith(":")) return rootId
        val dcim = find(rootId, "DCIM", true) ?: return null
        return find(dcim, "MLVCam", true)
    }

    class Doc(val name: String, val bytes: Long, val modified: Long, val uri: Uri)

    // The files in its folder (as the player lists them)
    fun files(): List<Doc> {
        val folder = existingFolder() ?: return emptyList()
        val found = mutableListOf<Doc>()
        try {
            val kids = DocumentsContract.buildChildDocumentsUriUsingTree(tree, folder)
            val cols = arrayOf(Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_SIZE,
                Document.COLUMN_LAST_MODIFIED, Document.COLUMN_MIME_TYPE)
            cr.query(kids, cols, null, null, null)?.use {
                while (it.moveToNext())
                    if (it.getString(4) != Document.MIME_TYPE_DIR)
                        found.add(Doc(it.getString(1), it.getLong(2), it.getLong(3), DocumentsContract.buildDocumentUriUsingTree(tree, it.getString(0))))
            }
        } catch (e: Exception) {
            Log.w(MainActivity.TAG, "drive: can't list: $e")
        }
        return found
    }

    // The reader's opener: a file of the folder by name, to read
    fun reader() = FileOpener { name ->
        try {
            val folder = existingFolder() ?: return@FileOpener -1
            val id = find(folder, name, false) ?: return@FileOpener -1
            cr.openFileDescriptor(DocumentsContract.buildDocumentUriUsingTree(tree, id), "r")?.detachFd() ?: -1
        } catch (e: Exception) {
            -1
        }
    }

    private fun child(parent: String, name: String): String? {
        try {
            val kids = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent)
            cr.query(kids, arrayOf(Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE), null, null, null)?.use {
                while (it.moveToNext())
                    if (it.getString(1) == name && it.getString(2) == Document.MIME_TYPE_DIR) return it.getString(0)
            }
            val made = DocumentsContract.createDocument(cr, DocumentsContract.buildDocumentUriUsingTree(tree, parent), Document.MIME_TYPE_DIR, name)
            return made?.let { DocumentsContract.getDocumentId(it) }
        } catch (e: Exception) {
            Log.w(MainActivity.TAG, "drive: $name: $e")
            return null
        }
    }

    private fun create(name: String): Uri? = try {
        folder()?.let {
            // (octet-stream: the name kept as it is)
            DocumentsContract.createDocument(cr, DocumentsContract.buildDocumentUriUsingTree(tree, it), "application/octet-stream", name)
        }
    } catch (e: Exception) {
        Log.w(MainActivity.TAG, "drive: can't create $name: $e")
        null
    }

    // (from the recorder's writer thread too)
    override fun open(name: String): Int {
        folderId = null   // (looked up again: the drive may have been swapped since)
        val uri = create(name) ?: return -1
        return try {
            cr.openFileDescriptor(uri, "rw")?.detachFd() ?: -1
        } catch (e: Exception) {
            Log.w(MainActivity.TAG, "drive: can't open $name: $e")
            -1
        }
    }

    // Its free space (through a file made and deleted: a document tree tells nothing of it), -1: unknown
    fun freeBytes(): Long {
        folderId = null
        val uri = create(".MLVCam-probe") ?: return -1
        return try {
            cr.openFileDescriptor(uri, "rw")?.use { val s = Os.fstatvfs(it.fileDescriptor); s.f_bavail * s.f_frsize } ?: -1
        } catch (e: Exception) {
            -1
        } finally {
            try { DocumentsContract.deleteDocument(cr, uri) } catch (e: Exception) {}
        }
    }

    companion object {
        // Whether a USB storage device (mass storage, class 8) is plugged in, mounted or not
        fun storagePlugged(usb: UsbManager): Boolean = usb.deviceList.values.any { d ->
            d.deviceClass == 8 || (0 until d.interfaceCount).any { d.getInterface(it).interfaceClass == 8 }
        }
    }
}
