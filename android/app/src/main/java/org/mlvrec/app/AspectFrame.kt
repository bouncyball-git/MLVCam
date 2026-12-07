// A frame of a set aspect ratio (the preview's, as shown), as large as fits its parent.
// SPDX-License-Identifier: GPL-2.0-or-later
package org.mlvrec.app

import android.content.Context
import android.util.AttributeSet
import android.widget.FrameLayout

class AspectFrame(context: Context, attrs: AttributeSet? = null) : FrameLayout(context, attrs) {
    private var ratio = 0.0  // width / height (0: the parent's)

    fun setAspect(width: Int, height: Int) {
        ratio = if (width > 0 && height > 0) width.toDouble() / height else 0.0
        requestLayout()
    }

    override fun onMeasure(widthMeasureSpec: Int, heightMeasureSpec: Int) {
        if (ratio <= 0) return super.onMeasure(widthMeasureSpec, heightMeasureSpec)
        var w = MeasureSpec.getSize(widthMeasureSpec)
        var h = MeasureSpec.getSize(heightMeasureSpec)
        if (w > h * ratio) w = (h * ratio).toInt() else h = (w / ratio).toInt()
        super.onMeasure(MeasureSpec.makeMeasureSpec(w, MeasureSpec.EXACTLY), MeasureSpec.makeMeasureSpec(h, MeasureSpec.EXACTLY))
    }
}
