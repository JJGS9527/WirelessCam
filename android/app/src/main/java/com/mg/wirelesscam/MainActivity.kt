package com.mg.wirelesscam

import android.Manifest
import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ApplicationInfo
import android.content.pm.PackageManager
import android.content.res.Configuration
import android.os.BatteryManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.MotionEvent
import android.view.WindowManager
import com.mg.wirelesscam.core.AppState
import com.mg.wirelesscam.core.Prefs
import com.mg.wirelesscam.ui.MainScreen
import com.mg.wirelesscam.ui.ScreenState

/**
 * Status screen only (the preview is shown on the computer). Keeps the screen on while open and
 * dims it after a minute without touches to save battery and heat.
 */
class MainActivity : Activity() {
    private val ui = Handler(Looper.getMainLooper())
    private lateinit var prefs: Prefs
    private lateinit var screen: MainScreen
    private var lastTouchMs = SystemClock.elapsedRealtime()
    private var dimmed = false

    private val tick = object : Runnable {
        override fun run() {
            refresh()
            ui.postDelayed(this, 500)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        window.statusBarColor = MainScreen.BG
        window.navigationBarColor = MainScreen.BG
        prefs = Prefs(this)
        screen = MainScreen(this, onResetPairing = { confirmResetPairing() }, onQuit = { quit() }) { key, value ->
            if (AppState.serviceRunning && (!AppState.recording || key == "zoomStep" || key == "zoom")) {
                startService(Intent(this, CamService::class.java).putExtra(key, value))
            }
        }
        setContentView(screen.build(isLandscape()))
        refresh()
        val need = requiredPermissions().filter { checkSelfPermission(it) != PackageManager.PERMISSION_GRANTED }
        if (need.isEmpty()) startCamService() else requestPermissions(need.toTypedArray(), REQ_PERMISSIONS)
    }

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        // The activity handles rotation itself (the camera service keeps running): new layout only.
        setContentView(screen.build(isLandscape()))
        refresh()
    }

    override fun onResume() {
        super.onResume()
        ui.post(tick)
    }

    override fun onPause() {
        ui.removeCallbacks(tick)
        super.onPause()
    }

    override fun dispatchTouchEvent(ev: MotionEvent): Boolean {
        lastTouchMs = SystemClock.elapsedRealtime()
        if (dimmed) setDimmed(false)
        return super.dispatchTouchEvent(ev)
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        val ok = listOf(Manifest.permission.CAMERA, Manifest.permission.RECORD_AUDIO)
            .all { checkSelfPermission(it) == PackageManager.PERMISSION_GRANTED }
        if (ok) startCamService() else AppState.error("需要相机和麦克风权限才能工作，请在系统设置里允许")
    }

    private fun isLandscape() = resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE

    private fun requiredPermissions(): List<String> {
        val list = mutableListOf(Manifest.permission.CAMERA, Manifest.permission.RECORD_AUDIO)
        if (Build.VERSION.SDK_INT >= 33) list += Manifest.permission.POST_NOTIFICATIONS
        return list
    }

    private fun startCamService() {
        if (!AppState.serviceRunning) startForegroundService(Intent(this, CamService::class.java))
    }

    private fun quit() {
        AlertDialog.Builder(this)
            .setTitle("退出无线相机")
            .setMessage(if (AppState.recording) "正在录像。退出会停止录像并保存文件，电脑也会断开。" else "退出后电脑会断开，不能再控制这台手机。")
            .setPositiveButton("退出") { _, _ ->
                stopService(Intent(this, CamService::class.java))
                finish()
            }
            .setNegativeButton("取消", null)
            .show()
    }

    private fun confirmResetPairing() {
        AlertDialog.Builder(this)
            .setTitle("重置配对")
            .setMessage("会换一个新的配对码，已经配对过的电脑都需要重新输入配对码。")
            .setPositiveButton("重置") { _, _ ->
                prefs.clearTokens()
                prefs.newPin()
                refresh()
            }
            .setNegativeButton("取消", null)
            .show()
    }

    private fun refresh() {
        val bat = registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
        val level = bat?.getIntExtra(BatteryManager.EXTRA_LEVEL, -1) ?: -1
        val scale = bat?.getIntExtra(BatteryManager.EXTRA_SCALE, 100) ?: 100
        val plugged = (bat?.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) ?: 0) != 0
        val temp = (bat?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0) ?: 0) / 10.0
        val free = (getExternalFilesDir(null) ?: filesDir).usableSpace
        val err = AppState.lastError?.takeIf { System.currentTimeMillis() - AppState.lastErrorAtMs < 120_000 }
        val state =
            ScreenState(
                version = versionName(),
                ip = AppState.ipAddress,
                pin = prefs.pin,
                client = AppState.clientAddress,
                cameraText = AppState.cameraText,
                cameraSettings = AppState.cameraSettings,
                minZoom = AppState.minZoom, maxZoom = AppState.maxZoom,
                recording = AppState.recording,
                recordSeconds = if (AppState.recording) (SystemClock.elapsedRealtime() - AppState.recordStartedAtMs) / 1000 else 0,
                recordBytes = AppState.recordBytes,
                battery = if (level >= 0 && scale > 0) level * 100 / scale else -1,
                charging = plugged,
                tempC = temp,
                freeBytes = free,
                error = err,
            )
        screen.update(uiDemo(state))
        if (!dimmed && SystemClock.elapsedRealtime() - lastTouchMs > 60_000) setDimmed(true)
    }

    /**
     * Debug builds only, for checking the screen without a computer or a camera:
     * adb shell am start -n com.mg.wirelesscam/.MainActivity --es uiDemo connected|recording|error
     */
    private fun uiDemo(s: ScreenState): ScreenState {
        if (applicationInfo.flags and ApplicationInfo.FLAG_DEBUGGABLE == 0) return s
        val connected = s.copy(client = "/192.0.2.32:52144", cameraText = "录像模式 3840×2160 30 帧 H.264", error = null)
        return when (intent.getStringExtra("uiDemo")) {
            "connected" -> connected
            "recording" -> {
                if (demoStartMs == 0L) demoStartMs = SystemClock.elapsedRealtime() - 83_000
                val sec = (SystemClock.elapsedRealtime() - demoStartMs) / 1000
                connected.copy(recording = true, recordSeconds = sec, recordBytes = sec * 6_250_000L)
            }
            "error" -> connected.copy(client = null, error = "手机空间快用完了（剩余不到 200 MB），已自动停止录像", battery = 12, charging = false, tempC = 43.5)
            else -> s
        }
    }

    private var demoStartMs = 0L

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        demoStartMs = 0L
        refresh()
    }

    private fun versionName(): String = try {
        packageManager.getPackageInfo(packageName, 0).versionName ?: "?"
    } catch (_: Exception) {
        "?"
    }

    private fun setDimmed(dim: Boolean) {
        dimmed = dim
        val lp = window.attributes
        lp.screenBrightness = if (dim) 0.01f else WindowManager.LayoutParams.BRIGHTNESS_OVERRIDE_NONE
        window.attributes = lp
    }

    companion object {
        private const val REQ_PERMISSIONS = 1
    }
}
