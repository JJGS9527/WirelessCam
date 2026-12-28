package com.mg.wirelesscam

import android.app.Notification
import android.app.PendingIntent
import android.app.Service
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ServiceInfo
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.net.wifi.WifiManager
import android.os.BatteryManager
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import android.os.SystemClock
import android.view.OrientationEventListener
import com.mg.wirelesscam.camera.CameraController
import com.mg.wirelesscam.core.AppLog
import com.mg.wirelesscam.core.AppState
import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.core.FrameRatio
import com.mg.wirelesscam.core.Prefs
import com.mg.wirelesscam.media.PreviewPacket
import com.mg.wirelesscam.net.ControlServer
import com.mg.wirelesscam.net.Discovery
import com.mg.wirelesscam.net.FileServer
import org.json.JSONObject
import java.io.File
import java.net.Inet4Address

/** Runs the camera and the servers. Started by MainActivity while it is on screen. */
class CamService : Service() {
    private lateinit var prefs: Prefs
    private lateinit var mediaDir: File
    private var controller: CameraController? = null
    private lateinit var control: ControlServer
    private lateinit var files: FileServer
    private lateinit var discovery: Discovery
    private var wakeLock: PowerManager.WakeLock? = null
    private var lastWakeRenewalMs = 0L
    private var wifiLock: WifiManager.WifiLock? = null
    private var orientation: OrientationEventListener? = null
    private val main = Handler(Looper.getMainLooper())

    /** Closes the camera when no computer has been connected for a while (and nothing is recording). */
    private val idleCheck = object : Runnable {
        override fun run() {
            val c = controller ?: return
            if (AppState.clientAddress != null) return
            if (c.isRecording) {
                main.postDelayed(this, IDLE_AFTER_MS)
                return
            }
            c.pauseCamera()
        }
    }

    private val deviceTick = object : Runnable {
        override fun run() {
            try {
                deviceStatus()
                // Bound each acquisition. A stalled service can no longer keep the CPU awake forever.
                val now = SystemClock.elapsedRealtime()
                if (now - lastWakeRenewalMs >= WAKE_TIMEOUT_MS / 2) {
                    wakeLock?.acquire(WAKE_TIMEOUT_MS)
                    lastWakeRenewalMs = now
                }
            } catch (e: Exception) {
                AppLog.e(TAG, "device status", e)
            }
            main.postDelayed(this, 2000)
        }
    }

    override fun onCreate() {
        super.onCreate()
        startInForeground()
        AppLog.i(TAG, "service starting, app ${versionName()}")
        prefs = Prefs(this)
        mediaDir = File(getExternalFilesDir(null) ?: filesDir, "media").apply { mkdirs() }
        acquireLocks()
        AppState.serviceRunning = true
        AppState.ipAddress = wifiIp()

        controller = try {
            CameraController(this, prefs, mediaDir, cameraEvents)
        } catch (e: Exception) {
            AppLog.e(TAG, "camera init", e)
            AppState.cameraText = "相机初始化失败：${e.message}"
            AppState.error("相机初始化失败：${e.message}")
            null
        }
        AppState.minZoom = controller?.caps?.wideZoom ?: 1.0
        AppState.maxZoom = controller?.caps?.maxZoom ?: 1.0
        AppState.cameraSettings = controller?.settings
        control = ControlServer(CONTROL_PORT, prefs, controlCallbacks).also { it.start() }
        files = FileServer(
            HTTP_PORT,
            mediaDir,
            prefs,
            isBusy = { name -> controller?.recordingFileName() == name },
            onDeleted = { },
        ).also { it.start() }
        discovery = startDiscovery()

        orientation = object : OrientationEventListener(this) {
            override fun onOrientationChanged(o: Int) {
                if (o != ORIENTATION_UNKNOWN) controller?.deviceOrientation = o
            }
        }.also { if (it.canDetectOrientation()) it.enable() }

        controller?.start()
        main.post(deviceTick)
        main.postDelayed(idleCheck, IDLE_AFTER_MS)
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val camera = controller ?: return START_NOT_STICKY
        val step = intent?.getStringExtra("zoomStep")?.toIntOrNull()
        val zoom = intent?.getStringExtra("zoom")?.toDoubleOrNull()
        if (step == 1 || step == -1) {
            camera.updateSettings(JSONObject(), zoomStep = step)
        } else if (zoom != null && zoom.isFinite() && zoom in AppState.minZoom..AppState.maxZoom) {
            camera.updateSettings(JSONObject().put("zoom", zoom))
        } else if (!camera.isRecording) {
            val mode = intent?.getStringExtra("frameMode")
            val fit = intent?.getStringExtra("frameFit")
            val ratio = intent?.getStringExtra("frameRatio")
            val change = JSONObject()
            if (mode == CamSettings.FRAME_AUTO || mode == CamSettings.FRAME_LANDSCAPE || mode == CamSettings.FRAME_PORTRAIT) {
                change.put("frameMode", mode).put("rotation", CamSettings.ROTATION_AUTO)
            }
            if (ratio != null && (ratio == FrameRatio.NATIVE || ratio in FrameRatio.choices)) {
                change.put("frameRatio", ratio).put("frameMode", FrameRatio.mode(ratio))
                    .put("rotation", CamSettings.ROTATION_AUTO)
            }
            if (fit == CamSettings.FRAME_FILL || fit == CamSettings.FRAME_FIT) change.put("frameFit", fit)
            if (change.length() != 0) camera.updateSettings(change)
        }
        return START_NOT_STICKY
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onDestroy() {
        AppLog.i(TAG, "service stopping")
        main.removeCallbacks(deviceTick)
        main.removeCallbacks(idleCheck)
        orientation?.disable()
        controller?.shutdown()
        control.stop()
        files.stop()
        discovery.stop()
        try {
            wakeLock?.takeIf { it.isHeld }?.release()
        } catch (_: Exception) {
        }
        try {
            wifiLock?.release()
        } catch (_: Exception) {
        }
        AppState.cameraSettings = null
        AppState.serviceRunning = false
        AppState.clientAddress = null
        AppState.recording = false
        AppState.cameraText = "已停止"
        super.onDestroy()
    }

    private fun startInForeground() {
        val pi = PendingIntent.getActivity(
            this, 0, Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT,
        )
        val n = Notification.Builder(this, WcamApp.CHANNEL_ID)
            .setContentTitle(getString(R.string.notification_title))
            .setContentText(getString(R.string.notification_text))
            .setSmallIcon(R.drawable.ic_videocam)
            .setContentIntent(pi)
            .setOngoing(true)
            .build()
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            startForeground(
                NOTIFICATION_ID, n,
                ServiceInfo.FOREGROUND_SERVICE_TYPE_CAMERA or ServiceInfo.FOREGROUND_SERVICE_TYPE_MICROPHONE,
            )
        } else {
            startForeground(NOTIFICATION_ID, n)
        }
    }

    private fun acquireLocks() {
        try {
            wakeLock = getSystemService(PowerManager::class.java)
                .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "wcam:service")
                .apply {
                    setReferenceCounted(false)
                    acquire(WAKE_TIMEOUT_MS)
                    lastWakeRenewalMs = SystemClock.elapsedRealtime()
                }
        } catch (e: Exception) {
            AppLog.w(TAG, "wake lock", e)
        }
        try {
            // Keeps Wi-Fi out of power-save so the preview does not stutter.
            wifiLock = applicationContext.getSystemService(WifiManager::class.java)
                .createWifiLock(WifiManager.WIFI_MODE_FULL_LOW_LATENCY, "wcam")
                .apply {
                    setReferenceCounted(false)
                    acquire()
                }
        } catch (e: Exception) {
            AppLog.w(TAG, "wifi lock", e)
        }
    }

    private fun startDiscovery() =
        Discovery(this, DISCOVERY_PORT, CONTROL_PORT, HTTP_PORT, versionName(), prefs.pairingHint).also { it.start() }

    private fun deviceStatus() {
        val currentIp = wifiIp()
        if (currentIp.isNotEmpty() && currentIp != AppState.ipAddress) {
            // Republish on the new LAN after DHCP renewal or a Wi-Fi switch. Do not restart
            // the camera, encoder or an active transfer when the network interface changes.
            discovery.stop()
            discovery = startDiscovery()
        }
        AppState.ipAddress = currentIp
        val bat = registerReceiver(null, IntentFilter(Intent.ACTION_BATTERY_CHANGED))
        val level = bat?.getIntExtra(BatteryManager.EXTRA_LEVEL, -1) ?: -1
        val scale = bat?.getIntExtra(BatteryManager.EXTRA_SCALE, 100) ?: 100
        val temp = (bat?.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0) ?: 0) / 10.0
        val plugged = (bat?.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) ?: 0) != 0
        val thermal = getSystemService(PowerManager::class.java).currentThermalStatus
        val free = mediaDir.usableSpace
        control.sendJson(
            JSONObject().put("type", "device")
                .put("battery", if (level >= 0 && scale > 0) level * 100 / scale else -1)
                .put("charging", plugged)
                .put("batteryTempC", temp)
                .put("thermal", thermal)
                .put("freeBytes", free)
                .put("ip", AppState.ipAddress),
        )
        val c = controller
        if (c != null && c.isRecording && free < LOW_STORAGE_BYTES) {
            AppLog.w(TAG, "storage almost full, stopping the recording")
            c.stopRecording()
            cameraEvents.onError("storage", "手机空间快用完了（剩余不到 200 MB），已自动停止录像")
        }
    }

    // A VPN or cellular data can own the default route even with a working LAN.
    @Suppress("DEPRECATION") // allNetworks is available throughout our API range.
    private fun wifiIp(): String {
        return try {
            val cm = getSystemService(ConnectivityManager::class.java)
            val networks = (listOfNotNull(cm.activeNetwork) + cm.allNetworks).distinct()
            networks.firstNotNullOfOrNull { network ->
                val caps = cm.getNetworkCapabilities(network) ?: return@firstNotNullOfOrNull null
                if (caps.hasTransport(NetworkCapabilities.TRANSPORT_VPN) ||
                    (!caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) &&
                        !caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET))) {
                    return@firstNotNullOfOrNull null
                }
                cm.getLinkProperties(network)?.linkAddresses?.map { it.address }
                    ?.firstOrNull { it is Inet4Address && !it.isLoopbackAddress }?.hostAddress
            } ?: ""
        } catch (_: Exception) {
            ""
        }
    }

    private fun versionName(): String = try {
        packageManager.getPackageInfo(packageName, 0).versionName ?: "?"
    } catch (_: Exception) {
        "?"
    }

    private val cameraEvents = object : CameraController.Events {
        override fun onSettings(settings: CamSettings) {
            AppState.cameraSettings = settings
            control.sendJson(JSONObject().put("type", "settings").put("settings", settings.toJson()))
        }

        override fun onStatus(status: JSONObject) {
            AppState.recording = status.optBoolean("recording")
            AppState.recordBytes = status.optLong("recordBytes")
            control.sendJson(status)
        }

        override fun onPreviewFormat(width: Int, height: Int, rotation: Int) {
            control.sendJson(previewFormatJson(width, height, rotation))
        }

        override fun onPreviewPacket(packet: PreviewPacket) {
            control.sendVideo(packet)
        }

        override fun onPhoto(info: JSONObject) {
            control.sendJson(info.put("type", "photoTaken"))
        }

        override fun onRecordStarted(info: JSONObject) {
            AppState.recording = true
            AppState.recordStartedAtMs = SystemClock.elapsedRealtime()
            control.sendJson(info.put("type", "recordStarted"))
        }

        override fun onRecordFinished(info: JSONObject) {
            AppState.recording = false
            control.sendJson(info.put("type", "recordFinished"))
        }

        override fun onError(code: String, message: String) {
            AppLog.w(TAG, "error $code: $message")
            AppState.error(message)
            if (code == "record") AppState.recording = controller?.isRecording == true
            control.sendJson(JSONObject().put("type", "error").put("code", code).put("message", message))
        }

        override fun onCameraText(text: String) {
            AppState.cameraText = text
        }
    }

    private fun previewFormatJson(width: Int, height: Int, rotation: Int) = JSONObject()
        .put("type", "previewFormat")
        .put("codec", "h264")
        .put("width", width)
        .put("height", height)
        .put("rotation", rotation)
        .put("sourceRotation", controller?.sourceDegrees() ?: rotation)

    private val controlCallbacks = object : ControlServer.Callbacks {
        override fun welcome(): JSONObject {
            val j = JSONObject()
                .put("sourceId", prefs.sourceId)
                .put("pairingHint", prefs.pairingHint)
                .put(
                    "device",
                    JSONObject().put("model", Build.MODEL).put("manufacturer", Build.MANUFACTURER)
                        .put("android", Build.VERSION.RELEASE).put("sdk", Build.VERSION.SDK_INT).put("app", versionName()),
                )
                .put("ports", JSONObject().put("control", CONTROL_PORT).put("http", HTTP_PORT).put("discovery", DISCOVERY_PORT))
                .put("monoNs", System.nanoTime())
                .put("bootMinusMonoNs", SystemClock.elapsedRealtimeNanos() - System.nanoTime())
            val c = controller
            if (c != null) {
                val pf = c.previewFormat()
                j.put("capabilities", c.caps.toJson())
                    .put("settings", c.settings.toJson())
                    .put("previewFormat", previewFormatJson(pf[0], pf[1], pf[2]))
                    .put("recording", c.isRecording)
                    .put("recordFile", c.recordingFileName().orEmpty())
            } else {
                j.put("cameraError", AppState.lastError ?: "相机不可用")
            }
            return j
        }

        override fun onClientConnected(address: String) {
            AppState.clientAddress = address
            main.removeCallbacks(idleCheck)
            controller?.resumeCamera()
        }

        override fun onClientDisconnected(address: String) {
            AppState.clientAddress = null
            main.removeCallbacks(idleCheck)
            main.postDelayed(idleCheck, IDLE_AFTER_MS)
        }

        override fun onKeyframeNeeded() {
            controller?.requestKeyframe()
        }

        override fun onMessage(msg: JSONObject) {
            val c = controller
            if (c == null) {
                control.sendJson(JSONObject().put("type", "error").put("code", "camera").put("message", "相机不可用"))
                return
            }
            when (msg.optString("type")) {
                "set" -> c.updateSettings(msg.optJSONObject("settings") ?: JSONObject())
                "tapFocus" -> c.tapFocus(msg.optDouble("x", 0.5), msg.optDouble("y", 0.5))
                "resetFocus" -> c.resetFocus()
                "photo" -> c.takePhoto()
                "recordStart" -> c.startRecording()
                "recordStop" -> c.stopRecording()
                "keyframe" -> c.requestKeyframe()
                "debugOmit" -> {
                    val a = msg.optJSONArray("groups")
                    c.setDebugOmit((0 until (a?.length() ?: 0)).map { a!!.getString(it) }.toSet())
                }
                "debugFlags" -> {
                    val a = msg.optJSONArray("flags")
                    c.setDebugFlags((0 until (a?.length() ?: 0)).map { a!!.getString(it) }.toSet())
                }
                "getSettings" -> control.sendJson(JSONObject().put("type", "settings").put("settings", c.settings.toJson()))
                else -> control.sendJson(
                    JSONObject().put("type", "error").put("code", "unknown_command").put("message", "未知命令：${msg.optString("type")}"),
                )
            }
        }
    }

    companion object {
        private const val TAG = "Service"
        private const val NOTIFICATION_ID = 1
        const val CONTROL_PORT = 47801
        const val HTTP_PORT = 47802
        const val DISCOVERY_PORT = 47803
        private const val LOW_STORAGE_BYTES = 200_000_000L
        private const val WAKE_TIMEOUT_MS = 10 * 60_000L

        /** The camera closes this long after the computer disconnects. */
        private const val IDLE_AFTER_MS = 60_000L
    }
}
