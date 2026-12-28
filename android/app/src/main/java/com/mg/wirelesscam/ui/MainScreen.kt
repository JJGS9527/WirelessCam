package com.mg.wirelesscam.ui

import android.animation.ObjectAnimator
import android.animation.ValueAnimator
import android.app.Activity
import android.app.AlertDialog
import android.text.InputType
import android.widget.EditText
import java.util.Locale
import android.content.res.ColorStateList
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.RippleDrawable
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import com.mg.wirelesscam.R
import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.core.FrameRatio

/** What the screen shows; MainActivity fills it in twice a second. */
data class ScreenState(
    val version: String,
    val ip: String,
    val pin: String,
    /** Address of the connected computer, or null. */
    val client: String?,
    val cameraText: String,
    val cameraSettings: CamSettings?,
    val minZoom: Double, val maxZoom: Double,
    val recording: Boolean,
    val recordSeconds: Long,
    val recordBytes: Long,
    /** Percent, or -1 when unknown. */
    val battery: Int,
    val charging: Boolean,
    val tempC: Double,
    val freeBytes: Long,
    val error: String?,
)

/**
 * The phone's only screen (the picture is shown on the computer): how to connect, the
 * connection, the camera and the phone's battery, temperature and storage. Dark, in the colours
 * of the computer app. Portrait: one column; landscape (phone on a stand): two columns.
 */
class MainScreen(
    private val a: Activity,
    private val onResetPairing: () -> Unit,
    private val onQuit: () -> Unit,
    private val onFraming: (String, String) -> Unit,
) {
    private class Stat(val icon: ImageView, val value: TextView, val label: TextView)

    private val density = a.resources.displayMetrics.density
    private fun dp(v: Float) = (v * density + 0.5f).toInt()
    private fun dp(v: Int) = dp(v.toFloat())

    private val medium: Typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)

    private lateinit var statusDot: View
    private lateinit var statusText: TextView
    private lateinit var version: TextView
    private lateinit var waitBox: View
    private lateinit var address: TextView
    private val pinDigits = ArrayList<TextView>()
    private lateinit var connectedBox: View
    private lateinit var clientText: TextView
    private lateinit var pairedText: TextView
    private lateinit var recBadge: View
    private lateinit var cameraText: TextView
    private val modes = mutableMapOf<String, TextView>()
    private val ratios = mutableMapOf<String, TextView>()
    private val fits = mutableMapOf<String, TextView>()
    private lateinit var fitRow: View
    private val zoomItems = mutableMapOf<String, TextView>()
    private lateinit var recBox: View
    private lateinit var recTime: TextView
    private lateinit var recSize: TextView
    private lateinit var battery: Stat
    private lateinit var temperature: Stat
    private lateinit var storage: Stat
    private lateinit var errorBox: View
    private lateinit var errorText: TextView
    private var pulse: ObjectAnimator? = null
    private var pulsing = false
    private var last: ScreenState? = null

    /** Builds the views; call again when the orientation changes. */
    fun build(landscape: Boolean): View {
        pulse?.cancel()
        pulse = null
        pulsing = false
        pinDigits.clear()
        val pad = dp(18)
        val view: View = if (!landscape) {
            val col = column().apply { setPadding(pad, dp(14), pad, dp(20)) }
            col.addView(header())
            col.addView(connectCard(), block(16))
            col.addView(cameraCard(), block(12))
            col.addView(statsRow(), block(12))
            col.addView(errorBanner(), block(12))
            col.addView(buttons(), block(18))
            col.addView(footer(), block(14))
            scroll(col)
        } else {
            val row = LinearLayout(a).apply {
                orientation = LinearLayout.HORIZONTAL
                setPadding(pad, dp(10), pad, dp(10))
            }
            // The right column has no room for the footer; the hint matters less than the buttons.
            val left = column()
            left.addView(header())
            left.addView(connectCard(), block(14))
            val right = column()
            right.addView(cameraCard())
            right.addView(statsRow(), block(12))
            right.addView(errorBanner(), block(12))
            right.addView(buttons(), block(12))
            row.addView(scroll(left), LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f))
            row.addView(scroll(right), LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f).apply {
                marginStart = dp(16)
            })
            row
        }
        view.setBackgroundColor(BG)
        last?.let { update(it) }
        return view
    }

    fun update(s: ScreenState) {
        last = s
        val connected = s.client != null
        val noWifi = s.ip.isEmpty()
        val (status, dotColor) = when {
            s.recording -> "正在录像" to REC
            connected -> "已连接电脑" to OK
            noWifi -> "没有连接 Wi‑Fi" to WARN
            else -> "等待电脑连接" to ACCENT
        }
        setText(statusText, status)
        (statusDot.background as GradientDrawable).setColor(dotColor)
        setPulse(!connected || s.recording)
        setText(version, "v${s.version}")

        waitBox.visibility = if (connected) View.GONE else View.VISIBLE
        connectedBox.visibility = if (connected) View.VISIBLE else View.GONE
        setText(address, if (noWifi) "请先连接 Wi‑Fi" else s.ip)
        address.setTextColor(if (noWifi) WARN else TEXT)
        for (i in pinDigits.indices) setText(pinDigits[i], s.pin.getOrNull(i)?.toString() ?: "")
        setText(clientText, "电脑 " + hostOf(s.client ?: ""))
        setText(pairedText, "手机地址 ${s.ip.ifEmpty { "—" }}   配对码 ${s.pin}")

        recBadge.visibility = if (s.recording) View.VISIBLE else View.GONE
        setText(cameraText, s.cameraText)
        val settings = s.cameraSettings
        val editable = settings != null && !s.recording
        val ratio = settings?.frameRatio ?: FrameRatio.NATIVE
        showChoice(modes, ratio, editable)
        showChoice(ratios, ratio, editable)
        showChoice(fits, settings?.frameFit ?: CamSettings.FRAME_FILL, editable)
        fitRow.visibility = if (settings != null && settings.frameMode != CamSettings.FRAME_AUTO) View.VISIBLE else View.GONE
        val zoom = settings?.zoom ?: 1.0
        val zoomLabel = String.format(Locale.ROOT, "%.2f×", zoom)
        setText(zoomItems.getValue("edit"), zoomLabel)
        zoomItems.getValue("edit").contentDescription = "输入变焦倍率 $zoomLabel"
        for ((key, button) in zoomItems) {
            button.isEnabled = settings != null && s.maxZoom > s.minZoom &&
                (key != "-1" || zoom > s.minZoom + .0001) && (key != "1" || zoom < s.maxZoom - .0001)
            button.alpha = if (button.isEnabled) 1f else .5f
        }
        recBox.visibility = if (s.recording) View.VISIBLE else View.GONE
        if (s.recording) {
            val t = s.recordSeconds
            setText(recTime, "%02d:%02d:%02d".format(t / 3600, t / 60 % 60, t % 60))
            setText(recSize, sizeText(s.recordBytes))
        }

        val lowBattery = s.battery in 0..15 && !s.charging
        setStat(battery, if (s.battery >= 0) "${s.battery}%" else "—", if (s.charging) "充电中" else "电量", if (lowBattery) WARN else TEXT)
        val hot = s.tempC >= 42
        setStat(temperature, if (s.tempC > 0) "%.1f°C".format(s.tempC) else "—", if (hot) "温度偏高" else "电池温度", if (hot) WARN else TEXT)
        val full = s.freeBytes in 0 until 2_000_000_000L
        setStat(storage, if (s.freeBytes >= 0) sizeText(s.freeBytes) else "—", if (full) "空间不足" else "剩余空间", if (full) WARN else TEXT)

        // A camera problem is already the camera card's text; the banner is for everything else.
        errorBox.visibility = if (s.error.isNullOrEmpty() || s.error == s.cameraText) View.GONE else View.VISIBLE
        setText(errorText, s.error ?: "")
    }

    // ------------------------------------------------------------------ parts

    private fun header(): View {
        val row = LinearLayout(a).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        val logo = FrameLayout(a).apply {
            background = GradientDrawable(GradientDrawable.Orientation.TL_BR, intArrayOf(0xFF4D97FF.toInt(), 0xFF2257D6.toInt())).apply {
                cornerRadius = dp(13f).toFloat()
            }
            addView(icon(R.drawable.ic_videocam, 0xFFFFFFFF.toInt()), FrameLayout.LayoutParams(dp(24), dp(24), Gravity.CENTER))
        }
        row.addView(logo, LinearLayout.LayoutParams(dp(46), dp(46)))
        val texts = column().apply { setPadding(dp(12), 0, 0, 0) }
        texts.addView(text("无线相机", 21f, TEXT, bold = true))
        val statusRow = LinearLayout(a).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        statusDot = View(a).apply { background = GradientDrawable().apply { shape = GradientDrawable.OVAL; setColor(ACCENT) } }
        statusRow.addView(statusDot, LinearLayout.LayoutParams(dp(8), dp(8)).apply { marginEnd = dp(7) })
        statusText = text("", 13.5f, DIM)
        statusRow.addView(statusText)
        texts.addView(statusRow, block(3))
        row.addView(texts, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        version = text("", 12f, FAINT).apply {
            background = rounded(CHIP, 10f)
            setPadding(dp(9), dp(3), dp(9), dp(4))
        }
        row.addView(version)
        return row
    }

    private fun connectCard(): View {
        val c = card()
        // Waiting for a computer: the address and the pairing code, large.
        val wait = column()
        wait.addView(caption(R.drawable.ic_wifi, "手机地址"))
        address = text("", 28f, TEXT, bold = true).apply { fontFeatureSettings = "tnum" }
        wait.addView(address, block(4))
        wait.addView(caption(R.drawable.ic_key, "配对码"), block(18))
        val pins = LinearLayout(a).apply { orientation = LinearLayout.HORIZONTAL }
        for (i in 0 until 6) {
            val digit = text("", 30f, TEXT, bold = true).apply {
                gravity = Gravity.CENTER
                fontFeatureSettings = "tnum"
                background = rounded(BOX, 12f, BOX_LINE)
            }
            pinDigits += digit
            pins.addView(digit, LinearLayout.LayoutParams(0, dp(62), 1f).apply { if (i > 0) marginStart = dp(8) })
        }
        wait.addView(pins, block(10))
        wait.addView(
            text("首次连接时，在电脑上输入配对码。以后打开本应用，电脑会在同一 Wi‑Fi 下自动寻找这台手机，地址变了也能重连。", 13.5f, DIM).apply {
                setLineSpacing(0f, 1.25f)
            },
            block(16),
        )
        waitBox = wait
        c.addView(wait)

        // Connected.
        val conn = column()
        val top = LinearLayout(a).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        top.addView(icon(R.drawable.ic_check_circle, OK), LinearLayout.LayoutParams(dp(34), dp(34)))
        val t = column().apply { setPadding(dp(12), 0, 0, 0) }
        t.addView(text("已连接电脑", 19f, OK, bold = true))
        clientText = text("", 14f, DIM).apply { fontFeatureSettings = "tnum" }
        t.addView(clientText, block(2))
        top.addView(t)
        conn.addView(top)
        conn.addView(divider(), LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(1)).apply { topMargin = dp(14) })
        pairedText = text("", 13f, FAINT).apply { fontFeatureSettings = "tnum" }
        conn.addView(pairedText, block(12))
        conn.addView(text("可在下方选择画幅，在电脑上预览和拍摄。", 13f, FAINT), block(4))
        connectedBox = conn
        c.addView(conn)
        return c
    }

    private fun cameraCard(): View {
        val c = card()
        val top = LinearLayout(a).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        top.addView(icon(R.drawable.ic_videocam, DIM), LinearLayout.LayoutParams(dp(18), dp(18)).apply { marginEnd = dp(8) })
        top.addView(text("相机", 13.5f, DIM, bold = true), LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        val badge = LinearLayout(a).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            background = rounded(REC_BG, 12f)
            setPadding(dp(10), dp(4), dp(11), dp(4))
            addView(View(a).apply { background = GradientDrawable().apply { shape = GradientDrawable.OVAL; setColor(REC) } },
                LinearLayout.LayoutParams(dp(7), dp(7)).apply { marginEnd = dp(6) })
            addView(text("录像中", 12f, REC_TEXT, bold = true))
        }
        recBadge = badge
        top.addView(badge)
        c.addView(top)
        cameraText = text("", 15.5f, TEXT).apply { setLineSpacing(0f, 1.2f) }
        c.addView(cameraText, block(10))
        c.addView(choiceRow("画幅", "frameRatio", modes,
            FrameRatio.NATIVE to "自动", "16:9" to "横 16:9", "9:16" to "竖 9:16"), block(12))
        c.addView(choiceRow("比例", "frameRatio", ratios,
            "1:1" to "方 1:1", "4:3" to "横 4:3", "3:4" to "竖 3:4"), block(8))
        fitRow = choiceRow("取景", "frameFit", fits, CamSettings.FRAME_FILL to "居中裁满", CamSettings.FRAME_FIT to "完整留边")
        c.addView(fitRow, block(8))
        c.addView(choiceRow("变焦", "zoomStep", zoomItems,
            "-1" to "−0.01", "edit" to "1.00×", "1" to "+0.01"), block(8))
        val rec = LinearLayout(a).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.BOTTOM
        }
        recTime = text("", 34f, REC_TEXT, bold = true).apply { fontFeatureSettings = "tnum" }
        rec.addView(recTime, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        recSize = text("", 14f, DIM).apply {
            fontFeatureSettings = "tnum"
            setPadding(0, 0, 0, dp(7))
        }
        rec.addView(recSize)
        recBox = rec
        c.addView(rec, block(6))
        return c
    }

    private fun choiceRow(title: String, key: String, choices: MutableMap<String, TextView>,
                          vararg options: Pair<String, String>): View {
        choices.clear()
        return LinearLayout(a).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            addView(text(title, 13.5f, DIM), LinearLayout.LayoutParams(dp(40), ViewGroup.LayoutParams.WRAP_CONTENT))
            for ((value, caption) in options) {
                val item = button(caption, TEXT) {
                    if (key == "zoomStep" && value == "edit") enterZoom() else onFraming(key, value)
                }.apply {
                    textSize = 14f
                    contentDescription = "$title，$caption"
                }
                choices[value] = item
                addView(item, LinearLayout.LayoutParams(0, dp(44), 1f).apply { marginStart = dp(5) })
            }
        }
    }

    private fun enterZoom() {
        val state = last ?: return
        val factor = state.cameraSettings?.zoom ?: return
        val input = EditText(a).apply {
            inputType = InputType.TYPE_CLASS_NUMBER or InputType.TYPE_NUMBER_FLAG_DECIMAL
            setSingleLine()
            setText(String.format(Locale.ROOT, "%.2f", factor))
            selectAll()
        }
        val range = String.format(Locale.ROOT, "%.2f× 至 %.2f×", state.minZoom, state.maxZoom)
        val dialog = AlertDialog.Builder(a).setTitle("精确变焦").setMessage(range)
            .setView(input).setPositiveButton("确定", null).setNegativeButton("取消", null).show()
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener {
            val text = input.text.toString().trim().replace(',', '.')
            val zoom = text.toDoubleOrNull()
            if (zoom == null || zoom !in state.minZoom..state.maxZoom || text.substringAfter('.', "").length > 2) {
                input.error = "请输入 $range 的数值，最多两位小数"
            } else {
                onFraming("zoom", zoom.toString())
                dialog.dismiss()
            }
        }
    }

    private fun showChoice(items: Map<String, TextView>, current: String, editable: Boolean) {
        for ((key, item) in items) {
            val selected = current == key
            if (selected != item.isSelected || item.tag == null) {
                item.isSelected = selected
                item.tag = key
                item.setTextColor(if (selected) 0xFFFFFFFF.toInt() else TEXT)
                item.background = RippleDrawable(ColorStateList.valueOf(0x33FFFFFF),
                    rounded(if (selected) 0xFF265BA4.toInt() else BOX, 9f, if (selected) ACCENT else BUTTON_LINE), null)
            }
            item.isEnabled = editable
            item.alpha = if (editable) 1f else .6f
        }
    }

    private fun statsRow(): View {
        val row = LinearLayout(a).apply { orientation = LinearLayout.HORIZONTAL }
        fun tile(iconRes: Int, label: String, first: Boolean): Stat {
            val t = column().apply {
                background = rounded(CARD, 16f, CARD_LINE)
                setPadding(dp(14), dp(13), dp(12), dp(13))
            }
            val i = icon(iconRes, DIM)
            t.addView(i, LinearLayout.LayoutParams(dp(18), dp(18)))
            val v = text("—", 18f, TEXT, bold = true).apply { fontFeatureSettings = "tnum" }
            t.addView(v, block(8))
            val l = text(label, 12f, DIM)
            t.addView(l, block(1))
            row.addView(t, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f).apply {
                if (!first) marginStart = dp(10)
            })
            return Stat(i, v, l)
        }
        battery = tile(R.drawable.ic_battery, "电量", true)
        temperature = tile(R.drawable.ic_thermostat, "电池温度", false)
        storage = tile(R.drawable.ic_storage, "剩余空间", false)
        return row
    }

    private fun errorBanner(): View {
        val row = LinearLayout(a).apply {
            orientation = LinearLayout.HORIZONTAL
            background = rounded(WARN_BG, 14f)
            setPadding(dp(14), dp(12), dp(14), dp(12))
        }
        row.addView(icon(R.drawable.ic_info, WARN), LinearLayout.LayoutParams(dp(18), dp(18)).apply {
            marginEnd = dp(10)
            topMargin = dp(1)
        })
        errorText = text("", 13.5f, WARN_TEXT).apply { setLineSpacing(0f, 1.2f) }
        row.addView(errorText, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        errorBox = row
        return row
    }

    private fun buttons(): View {
        val row = LinearLayout(a).apply { orientation = LinearLayout.HORIZONTAL }
        row.addView(button("重置配对", TEXT, onResetPairing), LinearLayout.LayoutParams(0, dp(50), 1f))
        row.addView(button("退出", REC_TEXT, onQuit), LinearLayout.LayoutParams(0, dp(50), 1f).apply { marginStart = dp(10) })
        return row
    }

    private fun footer(): View = text("使用时请让这个界面留在前台。1 分钟无操作屏幕会自动变暗，点一下恢复。", 12f, FAINT).apply {
        gravity = Gravity.CENTER_HORIZONTAL
        setLineSpacing(0f, 1.25f)
    }

    // ------------------------------------------------------------------ helpers

    private fun setPulse(on: Boolean) {
        if (on == pulsing) return
        pulsing = on
        pulse?.cancel()
        pulse = null
        statusDot.alpha = 1f
        if (on) {
            pulse = ObjectAnimator.ofFloat(statusDot, View.ALPHA, 1f, 0.25f).apply {
                duration = 900
                repeatCount = ValueAnimator.INFINITE
                repeatMode = ValueAnimator.REVERSE
                start()
            }
        }
    }

    private fun setStat(s: Stat, value: String, label: String, color: Int) {
        setText(s.value, value)
        s.value.setTextColor(color)
        setText(s.label, label)
        s.icon.imageTintList = ColorStateList.valueOf(if (color == TEXT) DIM else color)
    }

    private fun setText(v: TextView, s: String) {
        if (v.text.toString() != s) v.text = s
    }

    private fun column() = LinearLayout(a).apply { orientation = LinearLayout.VERTICAL }

    private fun scroll(content: View) = ScrollView(a).apply {
        isFillViewport = true
        isVerticalScrollBarEnabled = false
        overScrollMode = View.OVER_SCROLL_NEVER
        addView(content)
    }

    private fun block(topDp: Int) = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
        topMargin = dp(topDp)
    }

    private fun card() = column().apply {
        background = rounded(CARD, 18f, CARD_LINE)
        setPadding(dp(18), dp(16), dp(18), dp(16))
    }

    private fun caption(iconRes: Int, label: String): View = LinearLayout(a).apply {
        orientation = LinearLayout.HORIZONTAL
        gravity = Gravity.CENTER_VERTICAL
        addView(icon(iconRes, DIM), LinearLayout.LayoutParams(dp(16), dp(16)).apply { marginEnd = dp(7) })
        addView(text(label, 13.5f, DIM))
    }

    private fun divider() = View(a).apply { setBackgroundColor(CARD_LINE) }

    private fun text(s: String, sizeSp: Float, color: Int, bold: Boolean = false) = TextView(a).apply {
        text = s
        textSize = sizeSp
        setTextColor(color)
        typeface = if (bold) medium else Typeface.DEFAULT
        includeFontPadding = false
    }

    private fun icon(res: Int, tint: Int) = ImageView(a).apply {
        setImageResource(res)
        imageTintList = ColorStateList.valueOf(tint)
        scaleType = ImageView.ScaleType.FIT_CENTER
    }

    private fun rounded(color: Int, radiusDp: Float, line: Int = 0) = GradientDrawable().apply {
        cornerRadius = dp(radiusDp).toFloat()
        setColor(color)
        if (line != 0) setStroke(dp(1), line)
    }

    private fun button(label: String, color: Int, onClick: () -> Unit) = TextView(a).apply {
        text = label
        textSize = 15.5f
        setTextColor(color)
        typeface = medium
        gravity = Gravity.CENTER
        background = RippleDrawable(ColorStateList.valueOf(0x33FFFFFF), rounded(CARD, 14f, BUTTON_LINE), null)
        isClickable = true
        isFocusable = true
        setOnClickListener { onClick() }
    }

    companion object {
        // The computer app's dark theme (pc/ui/Theme.h), a little darker for the phone's OLED screen.
        const val BG = 0xFF111215.toInt()
        private const val CARD = 0xFF1C1E23.toInt()
        private const val CARD_LINE = 0xFF2A2D34.toInt()
        private const val BOX = 0xFF24272D.toInt()
        private const val BOX_LINE = 0xFF33373F.toInt()
        private const val BUTTON_LINE = 0xFF363A42.toInt()
        private const val CHIP = 0xFF22252A.toInt()
        private const val TEXT = 0xFFE8EAED.toInt()
        private const val DIM = 0xFF9AA0A6.toInt()
        private const val FAINT = 0xFF6E747D.toInt()
        private const val ACCENT = 0xFF3D8BFD.toInt()
        private const val OK = 0xFF4CC26A.toInt()
        private const val REC = 0xFFE5484D.toInt()
        private const val REC_TEXT = 0xFFFF7A7E.toInt()
        private const val REC_BG = 0xFF3A1C1F.toInt()
        private const val WARN = 0xFFE0A93A.toInt()
        private const val WARN_TEXT = 0xFFF0C56A.toInt()
        private const val WARN_BG = 0xFF2F2614.toInt()

        fun sizeText(bytes: Long): String = when {
            bytes >= 1_000_000_000L -> "%.1f GB".format(bytes / 1e9)
            bytes >= 1_000_000L -> "%.0f MB".format(bytes / 1e6)
            else -> "%.0f KB".format(maxOf(1.0, bytes / 1e3))
        }

        /** "/192.0.2.32:52144" -> "192.0.2.32". */
        fun hostOf(address: String): String {
            var s = address.trim().removePrefix("/")
            val colon = s.lastIndexOf(':')
            if (colon > 0 && s.indexOf(':') == colon) s = s.substring(0, colon)
            return s
        }
    }
}
