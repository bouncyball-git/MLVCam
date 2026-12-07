// A USB drive's folder, granted once through the document picker. Android shows apps a USB drive
// only so, never as a path (an SD card it may): its files are made as documents, each opened as a
// descriptor the native writer writes to.
//
// SPDX-License-Identifier: GPL-2.0-or-later
package org.mlvrec.app

import android.content.ContentResolver
import android.hardware.usb.UsbManager
import android.net.Uri
import android.provider.DocumentsContract
import android.provider.DocumentsContract.Document
import android.system.Os
import android.util.Log

// Native's file opener: a new file by name, a detached descriptor (read and write) or -1
fun interface FileOpener {
    fun open(name: String): Int
}

class Drive(private val cr: ContentResolver, val tree: Uri) : FileOpener {
    private val rootId = DocumentsContract.getTreeDocumentId(tree)
    private var folderId: String? = null

    // The drive's name (its root's), or null if it isn't there
    fun label(): String? = try {
        cr.query(DocumentsContract.buildDocumentUriUsingTree(tree, rootId), arrayOf(Document.COLUMN_DISPLAY_NAME), null, null, null)
            ?.use { if (it.moveToFirst()) it.getString(0) ?: "USB drive" else null }
    } catch (e: Exception) {
        null
    }

    // The files' folder: DCIM/mlvrec when the drive's root was granted (as a camera's card), else
    // the folder granted; made if need be
    private fun folder(): String? {
        folderId?.let { return it }
        var id = rootId
        if (rootId.endsWith(":")) {
            for (name in listOf("DCIM", "mlvrec")) id = child(id, name) ?: return null
        }
        folderId = id
        return id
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
        val uri = create(".mlvrec-probe") ?: return -1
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
