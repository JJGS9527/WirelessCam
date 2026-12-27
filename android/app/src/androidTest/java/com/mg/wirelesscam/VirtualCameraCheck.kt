package com.mg.wirelesscam

import android.Manifest
import android.content.Context
import android.content.pm.PackageManager
import android.os.Build
import android.os.SystemClock
import com.mg.wirelesscam.camera.CameraController
import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.core.Prefs
import com.mg.wirelesscam.media.PreviewPacket
import java.io.File
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import org.json.JSONObject

/** For a disposable AVD with an emulated back camera. Never connects to a real phone. */
internal class VirtualCameraCheck : CameraController.Events {
    private val notifications = LinkedBlockingQueue<String>()
    private val frames = AtomicInteger()
    private val formats = AtomicInteger()
    @Volatile private var recording: JSONObject? = null

    override fun onSettings(settings: CamSettings) { notifications.add("settings") }
    override fun onStatus(status: JSONObject) {}
    override fun onPreviewFormat(width: Int, height: Int, rotation: Int) { formats.incrementAndGet() }
    override fun onPreviewPacket(packet: PreviewPacket) {
        if (packet.data.isNotEmpty()) frames.incrementAndGet()
    }
    override fun onPhoto(info: JSONObject) {}
    override fun onRecordStarted(info: JSONObject) { notifications.add("started") }
    override fun onRecordFinished(info: JSONObject) {
        recording = info
        notifications.add("finished")
    }
    override fun onError(code: String, message: String) {
        notifications.add(if (code == "busy") code else "error $code $message")
    }
    override fun onCameraText(text: String) {}

    private fun await(expected: String) {
        val msg = notifications.poll(35, TimeUnit.SECONDS)
        check(msg == expected) { "Expected $expected, received $msg (preview " + frames.get() + ")" }
    }

    private fun moreFrames(count: Int) {
        val end = SystemClock.elapsedRealtime() + 25_000
        val wanted = frames.get() + count
        while (frames.get() < wanted) {
            check(notifications.isEmpty()) { "Unexpected camera event " + notifications.peek() }
            check(SystemClock.elapsedRealtime() < end) { "Preview stopped at " + frames.get() }
            SystemClock.sleep(30)
        }
    }

    fun run(context: Context): String {
        check(Build.HARDWARE in listOf("ranchu", "goldfish"))
        check(context.checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED)
        check(context.checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED) {
            "Enable the emulated camera on the test AVD"
        }
        val dir = File(context.cacheDir, "camera-check").apply { mkdirs() }
        val prefs = Prefs(context)
        val saved = prefs.loadSettings()
        var active: CameraController? = null
        try {
            prefs.saveSettings(CamSettings(videoWidth = 640, videoHeight = 480, fps = 30, rotation = 0))
            val camera = CameraController(context, prefs, dir, this)
            active = camera
            check(camera.caps.toJson().getBoolean("canBeauty"))
            fun update(values: JSONObject) {
                camera.updateSettings(values)
                await("settings")
            }
            camera.start()
            moreFrames(3)
            update(JSONObject().put("beautyEnabled", true))
            check(camera.settings.beautyActive)
            moreFrames(4)
            val baseline = formats.get()
            val spec = camera.settings
            camera.startRecording()
            await("started")
            moreFrames(6)
            update(JSONObject().put("beautySmooth", 40).put("beautyRosy", 32).put("beautyBright", 21))
            check(camera.settings.beautyRosy == 32 && prefs.loadSettings().beautyBright == 21)
            moreFrames(6)
            camera.updateSettings(JSONObject().put("beautyEnabled", false))
            await("busy")
            await("settings")
            check(camera.settings.beautyActive && camera.isRecording)
            update(JSONObject().put("beautySmooth", 0).put("beautyRosy", 0).put("beautyBright", 0))
            moreFrames(6)
            check(formats.get() == baseline) { "A strength change rebuilt the camera" }
            camera.stopRecording()
            await("finished")
            val video = checkNotNull(recording)
            check(video.getInt("videoFrames") > 6 && File(dir, video.getString("file")).length() > 0)
            update(JSONObject().put("beautyEnabled", false))
            check(!camera.settings.glRecording)
            moreFrames(3)
            return "Camera2 " + spec.videoWidth + "x" + spec.videoHeight +
                " previewPackets=" + frames.get() + " recorded=" + video.getInt("videoFrames") +
                " lock, live strength, bypass, stop, direct mode restored"
        } finally {
            active?.shutdown()
            prefs.saveSettings(saved)
        }
    }
}
