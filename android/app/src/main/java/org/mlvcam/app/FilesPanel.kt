// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The file browser, over the camera (in the HUD's layer: turned with it): the recordings and
// stills (Library's), newest first, each with its first frame and what it is; All / Videos /
// Stills; as a list (a row each: its picture, then what it is) or a grid (the pictures alone, the
// length or DNG on each), the choice kept; a tap plays one (the player). A long press starts a
// selection: taps then add or take files, Delete deletes them all at once, Cancel (or Back) ends it.
// A tap outside, ✕ or Back closes it.
package org.mlvcam.app

import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.RectF
import android.text.TextUtils
import android.util.LruCache
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.BaseAdapter
import android.widget.FrameLayout
import android.widget.GridView
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.TextView
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import kotlin.math.min
import kotlin.math.roundToInt

class FilesPanel(context: Context) : FrameLayout(context) {
    var onPlay: ((Library.Item, Int) -> Unit)? = null   // (the item, the filter: 0 all, 1 videos, 2 stills)
    var onClose: (() -> Unit)? = null

    private val thumbSide = context.dpx(240f)   // (the thumbnails' longer side, made: 2× shown)
    private val thumbs = object : LruCache<String, Bitmap>(32 shl 20) {   // (bytes)
        override fun sizeOf(key: String, value: Bitmap) = value.byteCount
    }
    private val facts = HashMap<String, Library.Facts>()
    private val failed = HashSet<String>()
    private val pending = HashSet<String>()
    // (two at a time, gone after 5 s with nothing to do; once released, what still comes dropped)
    private val loader = java.util.concurrent.ThreadPoolExecutor(2, 2, 5L, java.util.concurrent.TimeUnit.SECONDS,
        java.util.concurrent.LinkedBlockingQueue(), java.util.concurrent.ThreadPoolExecutor.DiscardPolicy()).apply { allowCoreThreadTimeOut(true) }
    private var all = listOf<Library.Item>()
    private var shown = listOf<Library.Item>()
    private var filter = 0   // 0 all, 1 videos, 2 stills
    private val prefs = context.getSharedPreferences("mlvcam", Context.MODE_PRIVATE)
    private var grid = prefs.getBoolean("filesGrid", false)   // (pictures in columns, else rows)
    // the thumbnails made for the screen as the player's (HDR on an HDR one), at Assist's middle
    // grey: those made at another grey dropped
    val screen = Screens.forBitmaps(Screens.kind(context))
    private var thumbGrey = prefs.getInt("grey", 1)
    private var scanning = false
    private var again = false   // (a refresh asked while scanning)
    // (the files selected, by key, in the order chosen: a long press starts it, none ends it)
    private val selected = LinkedHashSet<String>()
    private val selecting get() = selected.isNotEmpty()
    private val adapter by lazy { Adapter() }

    private val card = LinearLayout(context).apply {
        orientation = LinearLayout.VERTICAL
        background = panelDrawable(this, 16f, 0xE6101214.toInt())
        setPadding(dpx(12f), dpx(10f), dpx(12f), dpx(8f))
        isClickable = true   // (a tap on it: not outside)
    }
    private val title = TextView(context).apply {
        textSize = 15f
        typeface = Look.SANS_BOLD
        setTextColor(Look.TEXT)
        isSingleLine = true
    }
    private val chips = listOf("All", "Videos", "Stills").mapIndexed { i, t ->
        TextView(context).apply {
            text = t
            textSize = 12f
            typeface = Look.SANS
            gravity = Gravity.CENTER
            setPadding(dpx(12f), 0, dpx(12f), 0)
            minHeight = dpx(30f)
            setOnClickListener {
                filter = i
                show()
            }
        }
    }
    // (list or grid: shows the other, as its icon)
    private val mode = ModeIcon(context).apply {
        contentDescription = "list or grid"
        setOnClickListener { setGrid(!grid); prefs.edit().putBoolean("filesGrid", grid).apply() }
    }
    private val close = CloseIcon(context).apply {
        contentDescription = "close"
        setOnClickListener { onClose?.invoke() }
    }
    private val list = GridView(context).apply {
        isVerticalScrollBarEnabled = true
        selector = android.graphics.drawable.ColorDrawable(0x00000000)
        stretchMode = GridView.STRETCH_COLUMN_WIDTH
    }
    private val empty = TextView(context).apply {
        textSize = 13f
        setTextColor(Look.DIM)
        gravity = Gravity.CENTER
        setPadding(0, dpx(40f), 0, dpx(40f))
    }
    private val foot = TextView(context).apply {
        textSize = 11f
        typeface = Look.SANS
        setTextColor(Look.DIM)
        gravity = Gravity.CENTER
        setPadding(0, dpx(6f), 0, 0)
    }
    // (the selection's bar: how many and how large, Cancel, Delete; in the card, not a dialog:
    // turned with the layer)
    private val askText = TextView(context).apply {
        textSize = 12.5f
        isSingleLine = true
        ellipsize = TextUtils.TruncateAt.END
        setTextColor(Look.TEXT)
        layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
    }
    private val ask = LinearLayout(context).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        visibility = GONE
        setPadding(dpx(4f), dpx(8f), 0, dpx(2f))
        addView(askText)
        addView(button("Cancel", Look.TEXT) { cancelSelection() })
        addView(button("Delete", Look.REC) { delete() })
    }

    private fun button(t: String, color: Int, click: () -> Unit) = TextView(context).apply {
        text = t
        textSize = 13f
        typeface = Look.SANS_BOLD
        setTextColor(color)
        gravity = Gravity.CENTER
        setPadding(dpx(14f), dpx(8f), dpx(14f), dpx(8f))
        setOnClickListener { click() }
    }

    init {
        setBackgroundColor(0x99000000.toInt())
        isClickable = true
        setOnClickListener { onClose?.invoke() }   // (outside the card)
        val head = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dpx(4f), 0, 0, dpx(8f))
        }
        head.addView(title, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        for (c in chips) head.addView(c, LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply { marginStart = dpx(4f) })
        head.addView(mode, LinearLayout.LayoutParams(dpx(36f), dpx(30f)).apply { marginStart = dpx(6f) })
        head.addView(close, LinearLayout.LayoutParams(dpx(30f), dpx(30f)).apply { marginStart = dpx(6f) })   // (a circle)
        card.addView(head)
        val body = FrameLayout(context)
        body.addView(list, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))
        body.addView(empty, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT))
        list.emptyView = empty
        card.addView(body, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))
        card.addView(ask)
        card.addView(foot)
        addView(card, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.CENTER))
        setGrid(grid)
        list.setOnItemClickListener { _, _, pos, _ ->
            shown.getOrNull(pos)?.let { if (selecting) toggle(it) else onPlay?.invoke(it, filter) }
        }
        list.setOnItemLongClickListener { _, _, pos, _ ->
            shown.getOrNull(pos)?.let { toggle(it) }
            true
        }
        show()
    }

    // (the card: as wide as reads well, as tall as there's room, within the padding the HUD gives)
    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        val w = MeasureSpec.getSize(widthMeasureSpec) - paddingLeft - paddingRight
        val h = MeasureSpec.getSize(heightMeasureSpec) - paddingTop - paddingBottom
        val lp = card.layoutParams as LayoutParams
        lp.width = min(dpx(560f), w - dpx(16f))
        lp.height = h - dpx(16f)
        super.onMeasure(widthMeasureSpec, heightMeasureSpec)
    }

    private fun dpx(v: Float) = context.dpx(v)

    // As a list (one column of rows) or a grid (as many columns of pictures as fit, 104 dp at least)
    private fun setGrid(on: Boolean) {
        val first = list.firstVisiblePosition
        grid = on
        mode.grid = on
        if (on) {
            list.numColumns = GridView.AUTO_FIT
            list.columnWidth = dpx(104f)
            list.horizontalSpacing = dpx(6f)
            list.verticalSpacing = dpx(6f)
        } else {
            list.numColumns = 1
            list.horizontalSpacing = 0
            list.verticalSpacing = 0
        }
        list.adapter = adapter   // (its views made again, the other kind)
        list.setSelection(first)
    }

    // Looks again (on opening, and back from the player)
    fun refresh() {
        val grey = prefs.getInt("grey", 1)
        if (grey != thumbGrey) {
            thumbGrey = grey
            thumbs.evictAll()
            failed.clear()
        }
        if (scanning) {   // (once this one's done: again, it may have missed a change)
            again = true
            return
        }
        scanning = true
        if (all.isEmpty()) foot.text = "looking…"
        Thread {
            val found = try { Library.scan(context) } catch (_: Exception) { emptyList() }
            post {
                scanning = false
                all = found
                show()
                if (again) {
                    again = false
                    refresh()
                }
            }
        }.start()
    }

    private fun show() {
        shown = when (filter) {
            1 -> all.filter { it.isMlv }
            2 -> all.filter { !it.isMlv }
            else -> all
        }
        val videos = all.count { it.isMlv }
        title.text = "Files"
        chips.forEachIndexed { i, c ->
            val on = i == filter
            c.setTextColor(if (on) Look.ON_TEXT else Look.TEXT)
            c.background = panelDrawable(c, 15f, if (on) Look.ON else Look.PANEL)
        }
        empty.text = if (scanning) "looking…" else when (filter) {
            1 -> "No recordings in DCIM/MLVCam."
            2 -> "No stills in DCIM/MLVCam."
            else -> "No recordings or stills in DCIM/MLVCam."
        }
        foot.text = String.format(Locale.US, "%d videos · %d stills · %s   —   %s",
            videos, all.size - videos, size(all.sumOf { it.bytes }), if (selecting) "tap: select · Cancel: done" else "tap: play · hold: select")
        // (only what's shown stays selected: nothing deleted out of sight)
        val keys = shown.mapTo(HashSet()) { it.key }
        selected.retainAll(keys)
        showAsk()
        adapter.notifyDataSetChanged()
    }

    private fun toggle(item: Library.Item) {
        if (!selected.remove(item.key)) selected.add(item.key)
        show()
    }

    // The selection ended (Cancel, Back, the browser closed); false: there was none
    fun cancelSelection(): Boolean {
        if (!selecting) return false
        selected.clear()
        show()
        return true
    }

    private fun chosen() = shown.filter { it.key in selected }

    private fun showAsk() {
        ask.visibility = if (selecting) VISIBLE else GONE
        if (!selecting) return
        val items = chosen()
        val files = items.sumOf { maxOf(1, it.files.size + it.docs.size) }
        val bytes = size(items.sumOf { it.bytes })
        askText.text = if (files > items.size) String.format(Locale.US, "Delete %d (%d files, %s)?", items.size, files, bytes)
            else String.format(Locale.US, "Delete %d (%s)?", items.size, bytes)
    }

    private fun delete() {
        val items = chosen()
        selected.clear()
        showAsk()
        if (items.isEmpty()) return
        foot.text = String.format(Locale.US, "deleting %d…", items.size)
        Thread {
            val failed = items.filterNot { Library.delete(context, it) }
            post {
                all = all - items.toSet()
                show()
                if (failed.isNotEmpty()) foot.text = if (failed.size == 1) "${failed[0].name}: not all deleted"
                    else String.format(Locale.US, "%d not all deleted", failed.size)
                refresh()
            }
        }.start()
    }

    // (a recording's or a still's first frame: made once, two at a time)
    private fun load(item: Library.Item) {
        val key = item.key
        if (thumbs.get(key) != null || key in failed || !pending.add(key)) return
        loader.execute {
            val t = Library.thumb(context, item, thumbSide, screen, thumbGrey)
            post {
                pending.remove(key)
                if (t.bitmap != null) thumbs.put(key, t.bitmap) else failed.add(key)
                t.facts?.let { facts[key] = it }
                adapter.notifyDataSetChanged()
            }
        }
    }

    fun release() = loader.shutdownNow()

    private class Row(val root: View, val image: ImageView, val badge: TextView, val name: TextView, val line1: TextView, val line2: TextView,
                      val line3: TextView, val check: TextView)

    private inner class Adapter : BaseAdapter() {
        override fun getCount() = shown.size
        override fun getItem(position: Int) = shown[position]
        override fun getItemId(position: Int) = position.toLong()
        override fun getViewTypeCount() = 2
        override fun getItemViewType(position: Int) = if (grid) 1 else 0

        override fun getView(position: Int, convertView: View?, parent: ViewGroup): View {
            if (grid) return getTile(position, convertView)
            val row = (convertView ?: makeRow()).tag as Row
            val it = shown[position]
            val f = facts[it.key]
            row.name.text = it.name
            // what it is; its picture, rate and size; when and where
            val (kind, picture) = describe(it, f)
            row.line1.text = kind
            row.line2.text = (picture + size(it.bytes)).joinToString(" · ")
            row.line3.text = String.format(Locale.US, "%s · %s", SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.US).format(Date(it.modified)), it.where)
            val b = thumbs.get(it.key)
            row.image.setImageBitmap(b)
            if (b == null) load(it)
            row.badge.text = if (it.isMlv) f?.let { x -> if (x.fps > 0) duration(x.frames / x.fps) else null } ?: "▶" else "DNG"
            mark(row.root, row.check, it, 8f)
            return row.root
        }
    }

    private fun getTile(position: Int, convertView: View?): View {
        val tile = (convertView ?: makeTile()).tag as Tile
        val it = shown[position]
        val f = facts[it.key]
        val b = thumbs.get(it.key)
        tile.image.setImageBitmap(b)
        if (b == null) load(it)
        tile.badge.text = if (it.isMlv) f?.let { x -> if (x.fps > 0) duration(x.frames / x.fps) else null } ?: "▶" else "DNG"
        mark(tile.root, tile.check, it, 7f)
        return tile.root
    }

    // (while selecting: a ring on each picture, filled with a tick and the row or tile lit when chosen)
    private fun mark(root: View, check: TextView, item: Library.Item, radius: Float) {
        val on = item.key in selected
        check.visibility = if (selecting) VISIBLE else GONE
        check.text = if (on) "✓" else ""
        check.background = panelDrawable(check, 11f, if (on) Look.ON else 0x66000000, Look.TEXT)
        root.background = if (on) panelDrawable(root, radius, 0x40FFFFFF, 0) else null
    }

    // (the selection's mark: top left on a picture)
    private fun makeCheck(frame: FrameLayout) = TextView(context).apply {
        textSize = 13f
        typeface = Look.SANS_BOLD
        setTextColor(Look.ON_TEXT)
        gravity = Gravity.CENTER
        visibility = GONE
        frame.addView(this, LayoutParams(dpx(22f), dpx(22f), Gravity.START or Gravity.TOP).apply { setMargins(dpx(4f), dpx(4f), 0, 0) })
    }

    private class Tile(val root: View, val image: ImageView, val badge: TextView, val check: TextView)

    // (a grid's: its picture, 4:3 as wide as the column, the length or DNG on it)
    private fun makeTile(): View {
        val root = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            val tv = TypedValue()
            context.theme.resolveAttribute(android.R.attr.selectableItemBackground, tv, true)
            if (tv.resourceId != 0) foreground = context.getDrawable(tv.resourceId)
        }
        val frame = object : FrameLayout(context) {
            override fun onMeasure(w: Int, h: Int) {
                val width = MeasureSpec.getSize(w)
                super.onMeasure(w, MeasureSpec.makeMeasureSpec(width * 3 / 4, MeasureSpec.EXACTLY))
            }
        }.apply { background = panelDrawable(this, 6f, 0xFF000000.toInt()) }
        val image = ImageView(context).apply { scaleType = ImageView.ScaleType.FIT_CENTER }
        val badge = TextView(context).apply {
            textSize = 10f
            typeface = Look.SANS_BOLD
            setTextColor(Look.TEXT)
            setPadding(dpx(4f), dpx(1f), dpx(4f), dpx(1f))
            background = panelDrawable(this, 4f, 0xB3000000.toInt(), 0)
        }
        frame.addView(image, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))
        frame.addView(badge, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.END or Gravity.BOTTOM).apply {
            setMargins(0, 0, dpx(3f), dpx(3f))
        })
        root.addView(frame, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT))
        val tile = Tile(root, image, badge, makeCheck(frame))
        root.tag = tile
        return root
    }

    private fun makeRow(): View {
        val root = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dpx(4f), dpx(6f), dpx(4f), dpx(6f))
            val tv = TypedValue()
            context.theme.resolveAttribute(android.R.attr.selectableItemBackground, tv, true)
            if (tv.resourceId != 0) foreground = context.getDrawable(tv.resourceId)
        }
        val frame = FrameLayout(context).apply { background = panelDrawable(this, 6f, 0xFF000000.toInt()) }
        val image = ImageView(context).apply { scaleType = ImageView.ScaleType.FIT_CENTER }
        val badge = TextView(context).apply {
            textSize = 10f
            typeface = Look.SANS_BOLD
            setTextColor(Look.TEXT)
            setPadding(dpx(4f), dpx(1f), dpx(4f), dpx(1f))
            background = panelDrawable(this, 4f, 0xB3000000.toInt(), 0)
        }
        frame.addView(image, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))
        frame.addView(badge, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.END or Gravity.BOTTOM).apply {
            setMargins(0, 0, dpx(3f), dpx(3f))
        })
        root.addView(frame, LinearLayout.LayoutParams(dpx(128f), dpx(72f)))
        val texts = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dpx(10f), 0, 0, 0)
        }
        fun text(size: Float, bold: Boolean, color: Int) = TextView(context).apply {
            textSize = size
            typeface = if (bold) Look.SANS_BOLD else Look.SANS
            fontFeatureSettings = "tnum"
            setTextColor(color)
            isSingleLine = true
            ellipsize = TextUtils.TruncateAt.END
        }
        val name = text(14f, true, Look.TEXT)
        val line1 = text(11.5f, false, Look.TEXT)
        val line2 = text(11.5f, false, Look.TEXT)
        val line3 = text(11.5f, false, Look.DIM)
        texts.addView(name)
        texts.addView(line1)
        texts.addView(line2)
        texts.addView(line3)
        root.addView(texts, LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f))
        val row = Row(root, image, badge, name, line1, line2, line3, makeCheck(frame))
        root.tag = row
        return root
    }

    // ("MLV 2.1 · LJ92 · sound", ["4080×3070", "24 fps"]): the length is on the picture
    private fun describe(it: Library.Item, f: Library.Facts?): Pair<String, List<String>> {
        val picture = if (f != null && f.width > 0) listOf("${f.width}×${f.height}") else emptyList()
        if (!it.isMlv) return "DNG still" to picture
        if (f == null) return "MLV" to picture
        val codec = when (f.codec) { 0 -> "uncompressed"; 1 -> "LJ92"; 2 -> "LJ92 lossy"; else -> "" }
        val fps = if (f.fps > 0) String.format(Locale.US, if (f.fps % 1.0 == 0.0) "%.0f fps" else "%.3f fps", f.fps) else ""
        val mlv = if (f.version > 0) "MLV ${f.version / 10}.${f.version % 10}" else "MLV"
        return listOf(mlv, codec, if (f.sound) "sound" else "").filter { s -> s.isNotEmpty() }.joinToString(" · ") to
            (picture + fps).filter { s -> s.isNotEmpty() }
    }

    private fun duration(s: Double): String {
        val t = s.roundToInt()
        return if (t >= 3600) String.format(Locale.US, "%d:%02d:%02d", t / 3600, t / 60 % 60, t % 60)
               else String.format(Locale.US, "%d:%02d", t / 60, t % 60)
    }

    private fun size(b: Long) = if (b >= 1e9) String.format(Locale.US, "%.2f GB", b / 1e9) else String.format(Locale.US, "%.0f MB", b / 1e6)
}

// The browser's list / grid switch: drawn as the way it switches to (a grid's four squares, or a
// list's three rows), on the chips' glass
class ModeIcon(context: Context) : View(context) {
    var grid = false
        set(v) { field = v; invalidate() }
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Look.TEXT }

    init { background = panelDrawable(this, 15f, Look.PANEL) }

    override fun onDraw(c: Canvas) {
        val d = resources.displayMetrics.density
        val cx = width / 2f
        val cy = height / 2f
        val s = 6.5f * d   // (half the mark)
        if (grid) {   // (to a list: three rows, each a square and a line)
            for (i in -1..1) {
                val y = cy + i * s * 0.75f
                c.drawRect(cx - s, y - 1.6f * d, cx - s + 3.2f * d, y + 1.6f * d, paint)
                c.drawRoundRect(RectF(cx - s + 4.8f * d, y - 1.1f * d, cx + s, y + 1.1f * d), d, d, paint)
            }
        } else {      // (to a grid: four squares)
            val g = 1.4f * d
            for (x in 0..1) for (y in 0..1) {
                val l = cx - s + x * (s + g / 2)
                val t = cy - s + y * (s + g / 2)
                c.drawRoundRect(RectF(l, t, l + s - g / 2, t + s - g / 2), 1.2f * d, 1.2f * d, paint)
            }
        }
    }
}

// The browser's close button: an X in a circle of the chips' glass
class CloseIcon(context: Context) : View(context) {
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Look.TEXT
        style = Paint.Style.STROKE
        strokeCap = Paint.Cap.ROUND
        strokeWidth = 1.8f * context.resources.displayMetrics.density
    }

    init { background = panelDrawable(this, 15f, Look.PANEL) }

    override fun onDraw(c: Canvas) {
        val s = 5f * resources.displayMetrics.density   // (half the mark)
        val cx = width / 2f
        val cy = height / 2f
        c.drawLine(cx - s, cy - s, cx + s, cy + s, paint)
        c.drawLine(cx - s, cy + s, cx + s, cy - s, paint)
    }
}
