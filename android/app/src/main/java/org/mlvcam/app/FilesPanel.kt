// The file browser, over the camera (in the HUD's layer: turned with it): the recordings and
// stills (Library's), newest first, each with its first frame and what it is; All / Videos /
// Stills; a tap plays one (the player), a long press offers to delete it. A tap outside, ✕ or Back
// closes it.
//
// SPDX-License-Identifier: GPL-2.0-or-later
package org.mlvcam.app

import android.content.Context
import android.graphics.Bitmap
import android.text.TextUtils
import android.util.LruCache
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.BaseAdapter
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ListView
import android.widget.TextView
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors
import kotlin.math.min
import kotlin.math.roundToInt

class FilesPanel(context: Context) : FrameLayout(context) {
    var onPlay: ((Library.Item) -> Unit)? = null
    var onClose: (() -> Unit)? = null

    private val thumbSide = context.dpx(240f)   // (the thumbnails' longer side, made: 2× shown)
    private val thumbs = object : LruCache<String, Bitmap>(32 shl 20) {   // (bytes)
        override fun sizeOf(key: String, value: Bitmap) = value.byteCount
    }
    private val facts = HashMap<String, Library.Facts>()
    private val failed = HashSet<String>()
    private val pending = HashSet<String>()
    private val loader = Executors.newFixedThreadPool(2)
    private var all = listOf<Library.Item>()
    private var shown = listOf<Library.Item>()
    private var filter = 0   // 0 all, 1 videos, 2 stills
    private var scanning = false
    private var asking: Library.Item? = null   // (to delete: asked)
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
            setOnClickListener { filter = i; show() }
        }
    }
    private val close = TextView(context).apply {
        text = "✕"
        textSize = 18f
        setTextColor(Look.TEXT)
        gravity = Gravity.CENTER
        minWidth = dpx(40f)
        minHeight = dpx(36f)
        setOnClickListener { onClose?.invoke() }
    }
    private val list = ListView(context).apply {
        divider = null
        isVerticalScrollBarEnabled = true
        selector = android.graphics.drawable.ColorDrawable(0x00000000)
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
    // (a long press: delete it? in the card, not a dialog: turned with the layer)
    private val askText = TextView(context).apply {
        textSize = 12.5f
        setTextColor(Look.TEXT)
        layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f)
    }
    private val ask = LinearLayout(context).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        visibility = GONE
        setPadding(dpx(4f), dpx(8f), 0, dpx(2f))
        addView(askText)
        addView(button("Cancel", Look.TEXT) { asking = null; showAsk() })
        addView(button("Delete", Look.REC) { asking?.let { delete(it) } })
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
        head.addView(close)
        card.addView(head)
        val body = FrameLayout(context)
        body.addView(list, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))
        body.addView(empty, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT))
        list.emptyView = empty
        card.addView(body, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))
        card.addView(ask)
        card.addView(foot)
        addView(card, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.CENTER))
        list.adapter = adapter
        list.setOnItemClickListener { _, _, pos, _ -> shown.getOrNull(pos)?.let { onPlay?.invoke(it) } }
        list.setOnItemLongClickListener { _, _, pos, _ ->
            asking = shown.getOrNull(pos)
            showAsk()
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

    // Looks again (on opening, and back from the player)
    fun refresh() {
        if (scanning) return
        scanning = true
        if (all.isEmpty()) foot.text = "looking…"
        Thread {
            val found = try { Library.scan(context) } catch (_: Exception) { emptyList() }
            post {
                scanning = false
                all = found
                show()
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
        foot.text = String.format(Locale.US, "%d videos · %d stills · %s   —   tap: play · hold: delete",
            videos, all.size - videos, size(all.sumOf { it.bytes }))
        if (asking != null && asking !in all) asking = null
        showAsk()
        adapter.notifyDataSetChanged()
    }

    private fun showAsk() {
        val a = asking
        ask.visibility = if (a == null) GONE else VISIBLE
        if (a != null) askText.text = if (a.isMlv && a.files.size + a.docs.size > 1)
            "Delete ${a.name} (${a.files.size + a.docs.size} files, ${size(a.bytes)})?" else "Delete ${a.name} (${size(a.bytes)})?"
    }

    private fun delete(item: Library.Item) {
        asking = null
        showAsk()
        foot.text = "deleting ${item.name}…"
        Thread {
            val ok = Library.delete(context, item)
            post {
                if (!ok) foot.text = "${item.name}: not all deleted"
                all = all - item
                show()
                refresh()
            }
        }.start()
    }

    // (a recording's or a still's first frame: made once, two at a time)
    private fun load(item: Library.Item) {
        val key = item.key
        if (thumbs.get(key) != null || key in failed || !pending.add(key)) return
        loader.execute {
            val t = Library.thumb(context, item, thumbSide)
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
                      val line3: TextView)

    private inner class Adapter : BaseAdapter() {
        override fun getCount() = shown.size
        override fun getItem(position: Int) = shown[position]
        override fun getItemId(position: Int) = position.toLong()

        override fun getView(position: Int, convertView: View?, parent: ViewGroup): View {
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
            return row.root
        }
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
        val row = Row(root, image, badge, name, line1, line2, line3)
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
