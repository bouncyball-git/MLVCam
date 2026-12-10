// Copyright (C) 2026 bouncyball
// Licensed under the GNU General Public License, version 2 or later; see the LICENSE file at the project's root.
// SPDX-License-Identifier: GPL-2.0-or-later

// The help: assets/help/index.html in a WebView, offline, the whole screen, turning with the phone
// (or held as the camera's controls are, their rotation locked).
// The page is served from the APK with the app's version put in (its #version); nothing else is
// loaded, no JavaScript. Back: back through the page's links, then closed; ✕ in the corner: closed, ↑ by it: the top.
package org.mlvcam.app

import android.app.Activity
import android.graphics.Color
import android.os.Build
import android.os.Bundle
import android.view.Gravity
import android.view.WindowInsets
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.FrameLayout
import android.widget.TextView

class HelpActivity : Activity() {
    private lateinit var web: WebView
    private var back: Any? = null   // (API 33's Back callback)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        holdTurn(android.content.pm.ActivityInfo.SCREEN_ORIENTATION_SENSOR)   // (as the camera's controls: no upside down)
        val root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        web = WebView(this).apply {
            setBackgroundColor(Color.BLACK)   // (no white before the page)
            settings.javaScriptEnabled = false
            settings.allowFileAccess = false
            settings.allowContentAccess = false
            settings.textZoom = (resources.configuration.fontScale * 100).toInt()   // (Android's font size)
            webViewClient = object : WebViewClient() {
                // (the help alone: its own page and its anchors)
                override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest) =
                    !request.url.toString().startsWith(PAGE)

                override fun shouldInterceptRequest(view: WebView, request: WebResourceRequest): WebResourceResponse? {
                    if (request.url.toString().substringBefore('#') != PAGE) return null
                    return WebResourceResponse("text/html", "utf-8", page().byteInputStream())
                }
            }
        }
        root.addView(web, FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT))
        // (closed by ✕ too, as the browser and the player: Back is a swipe from an edge, not seen)
        val close = TextView(this).apply {
            text = "✕"
            textSize = 17f
            setTextColor(Look.TEXT)
            gravity = Gravity.CENTER
            background = panelDrawable(this, 20f, 0xB3000000.toInt())
            contentDescription = "Close"
            setOnClickListener { finish() }
        }
        val side = (40 * resources.displayMetrics.density).toInt()
        val margin = (12 * resources.displayMetrics.density).toInt()
        root.addView(close, FrameLayout.LayoutParams(side, side, Gravity.TOP or Gravity.END).apply { setMargins(margin, margin, margin, margin) })
        // (and ↑ left of it: back to the top)
        val top = TextView(this).apply {
            text = "↑"
            textSize = 19f
            setTextColor(Look.TEXT)
            gravity = Gravity.CENTER
            background = panelDrawable(this, 20f, 0xB3000000.toInt())
            contentDescription = "Back to the top"
            setOnClickListener { web.pageUp(true) }
        }
        root.addView(top, FrameLayout.LayoutParams(side, side, Gravity.TOP or Gravity.END).apply { setMargins(margin, margin, margin + side + margin / 2, margin) })
        // (the text clear of the camera's hole: the cutout's insets, the bars hidden)
        root.setOnApplyWindowInsetsListener { v, insets ->
            val c = insets.displayCutout
            v.setPadding(c?.safeInsetLeft ?: 0, c?.safeInsetTop ?: 0, c?.safeInsetRight ?: 0, c?.safeInsetBottom ?: 0)
            insets
        }
        setContentView(root)
        hideSystemBars()
        if (savedInstanceState == null) web.loadUrl(PAGE) else web.restoreState(savedInstanceState)
        if (Build.VERSION.SDK_INT >= 33) {
            val cb = android.window.OnBackInvokedCallback { goBack() }
            onBackInvokedDispatcher.registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, cb)
            back = cb
        }
    }

    // The page, its version the app's
    private fun page(): String {
        val html = assets.open("help/index.html").bufferedReader().use { it.readText() }
        @Suppress("DEPRECATION")
        val version = try { packageManager.getPackageInfo(packageName, 0).versionName } catch (e: Exception) { null } ?: return html
        return html.replace(Regex("""(<span id="version">)[^<]*(</span>)"""), "$1$version$2")
    }

    private fun goBack() {
        if (web.canGoBack()) web.goBack() else finish()
    }

    @Deprecated("Back before API 33")
    override fun onBackPressed() = goBack()

    override fun onSaveInstanceState(outState: Bundle) {
        super.onSaveInstanceState(outState)
        web.saveState(outState)
    }

    private fun hideSystemBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            @Suppress("DEPRECATION") window.setDecorFitsSystemWindows(false)
            window.insetsController?.let {
                it.hide(WindowInsets.Type.systemBars())
                it.systemBarsBehavior = android.view.WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
            }
            window.attributes = window.attributes.apply {
                layoutInDisplayCutoutMode = android.view.WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS
            }
        }
    }

    override fun onWindowFocusChanged(hasFocus: Boolean) {
        super.onWindowFocusChanged(hasFocus)
        if (hasFocus) hideSystemBars()
    }

    override fun onDestroy() {
        back?.let { if (Build.VERSION.SDK_INT >= 33) onBackInvokedDispatcher.unregisterOnBackInvokedCallback(it as android.window.OnBackInvokedCallback) }
        back = null
        web.destroy()
        super.onDestroy()
    }

    companion object {
        private const val PAGE = "file:///android_asset/help/index.html"
    }
}
