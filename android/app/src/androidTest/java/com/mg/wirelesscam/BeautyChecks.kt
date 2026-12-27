package com.mg.wirelesscam

import android.app.Activity
import android.app.Instrumentation
import android.graphics.Color
import android.graphics.Paint
import android.graphics.PixelFormat
import android.media.ImageReader
import android.opengl.GLES20
import java.nio.ByteBuffer
import java.util.concurrent.LinkedBlockingQueue
import android.os.Bundle
import android.os.SystemClock
import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.media.GlRelay
import com.mg.wirelesscam.media.PreviewEncoder
import com.mg.wirelesscam.media.Recorder
import java.io.File
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import org.json.JSONObject
import kotlin.math.abs

/**
 * Pixel checks on the actual OES texture, fragment shader and two EGL output
 * surfaces. Uses a generated test chart, no microphone or hardware camera.
 * Run the androidTest APK on an isolated device using am instrument -w.
 */
class BeautyChecks : Instrumentation() {
    private var encode = false
    private var camera = false
    private var face = false
    private var framing = false
    override fun onCreate(arguments: Bundle?) {
        encode = arguments?.getString("encode") == "true"
        camera = arguments?.getString("camera") == "emulated"
        face = arguments?.getString("face") == "true"
        framing = arguments?.getString("framing") == "true"
        super.onCreate(arguments)
        start()
    }

    override fun onStart() {
        val result = runCatching {
            if (framing) return@runCatching FramingChecks(targetContext).run()
            if (face) return@runCatching FaceChecks(targetContext, context).run()
            val pixelReport = checkSurfaces()
            val video = if (encode) " " + recordChart() else ""
            val controller = if (camera) " " + VirtualCameraCheck().run(targetContext) else ""
            pixelReport + video + controller
        }
        val message = result.getOrElse { "FAIL " + it.stackTraceToString().take(1500) }
        finish(if (result.isSuccess) Activity.RESULT_OK else Activity.RESULT_CANCELED,
            Bundle().apply { putString("report", message) })
    }

    // Optional encoder integration test runs only on a disposable, muted AVD.
    // No physical device, camera, paired connection or microphone is used.
    private fun recordChart(): String {
        check(android.os.Build.HARDWARE in listOf("ranchu", "goldfish"))
        check(targetContext.checkSelfPermission(android.Manifest.permission.RECORD_AUDIO) !=
            android.content.pm.PackageManager.PERMISSION_GRANTED)
        val dir = File(targetContext.cacheDir, "chart").apply { mkdirs() }
        val done = CountDownLatch(1)
        var report: JSONObject? = null
        var failure: String? = null
        val listener = object : Recorder.Listener {
            override fun onRecordStarted(info: JSONObject) {}
            override fun onTailDone() {}
            override fun onRecordFinished(info: JSONObject) { report = info; done.countDown() }
            override fun onRecordError(message: String) { failure = message; done.countDown() }
        }
        val original = CamSettings(beautyEnabled = true, beautySmooth = 0, beautyBright = 0, beautyRosy = 0)
        val rec = Recorder(Recorder.VideoSpec("video/avc", "h264", 640, 480, 30, 4_000_000), dir, listener)
        val stream = File(dir, "preview.h264").outputStream().buffered()
        var preview: PreviewEncoder? = null
        var relay: GlRelay? = null
        try {
            val pe = PreviewEncoder(320, 240, 1_200_000) { packet -> stream.write(packet.data) }
            preview = pe
            val output = GlRelay.Target(rec.inputSurface, 640, 480, 0, monotonic = true)
            val small = GlRelay.Target(pe.inputSurface, 320, 240, 30)
            val gl = GlRelay(640, 480, listOf(output, small), original)
            relay = gl
            val paint = Paint()
            fun emit() {
                val before = output.drawn.get()
                val canvas = gl.inputSurface.lockHardwareCanvas()
                try {
                    canvas.drawColor(Color.rgb(184,128,96))
                    paint.color = Color.rgb(42,108,202)
                    canvas.drawRect(320f,0f,640f,480f,paint)
                } finally {
                    gl.inputSurface.unlockCanvasAndPost(canvas)
                }
                val end = SystemClock.elapsedRealtime() + 4000
                while (output.drawn.get() == before && SystemClock.elapsedRealtime() < end && gl.error == null) {
                    SystemClock.sleep(4)
                }
                check(output.drawn.get() > before) { "Missing recorder input: " + gl.error }
                SystemClock.sleep(38)
            }
            rec.start(0)
            for (level in listOf(original, original.copy(beautyBright=100), original.copy(beautyRosy=100), original)) {
                gl.beauty = level
                repeat(12) { emit() }
            }
            rec.requestStop()
            repeat(4) { emit() }
            check(done.await(12, TimeUnit.SECONDS)) { "Recording did not complete" }
            check(failure == null) { failure.orEmpty() }
            val result = checkNotNull(report)
            check(result.getInt("videoFrames") >= 44) { "Too few frames " + result.getInt("videoFrames") }
            return "encoded=" + result.getString("file") + " frames=" + result.getInt("videoFrames") +
                " previewFrames=" + small.drawn.get()
        } finally {
            relay?.release()
            preview?.release()
            rec.release()
            stream.close()
        }
    }

    private fun checkSurfaces(): String {
        val width = 128
        val height = 64
        val original = CamSettings(beautyEnabled = true, beautySmooth = 0, beautyBright = 0, beautyRosy = 0)
        val full = ImageReader.newInstance(width, height, PixelFormat.RGBA_8888, 3)
        val small = ImageReader.newInstance(width / 4, height / 4, PixelFormat.RGBA_8888, 3)
        val record = GlRelay.Target(full.surface, width, height, 0, monotonic = true)
        val preview = GlRelay.Target(small.surface, width / 4, height / 4, 0)
        var relay: GlRelay? = null
        try {
            val rows = LinkedBlockingQueue<IntArray>()
            val gl = GlRelay(width, height, listOf(record, preview), original) { t ->
                val bytes = ByteBuffer.allocateDirect(t.width * 4)
                GLES20.glReadPixels(0, t.height / 2, t.width, 1, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, bytes)
                val status = GLES20.glGetError()
                check(status == GLES20.GL_NO_ERROR) { "GL error $status" }
                rows.add(IntArray(t.width * 3) { i -> bytes.get(i/3*4 + i%3).toInt() and 255 })
            }
            relay = gl
            fun drain(reader: ImageReader) {
                // The first software GL shader compilation can stall on a busy AVD.
                val stop = SystemClock.elapsedRealtime() + if (gl.received.get() <= 1) 30_000 else 8_000
                while (SystemClock.elapsedRealtime() < stop) {
                    val image = reader.acquireNextImage()
                    if (image != null) {
                        image.close()
                        return
                    }
                    check(gl.error == null) { gl.error.orEmpty() }
                    SystemClock.sleep(10)
                }
                error("No EGL frame, received=" + gl.received.get())
            }
            fun render(settings: CamSettings): IntArray {
                gl.beauty = settings
                val canvas = gl.inputSurface.lockHardwareCanvas()
                try {
                    val paint = Paint()
                    canvas.drawColor(Color.rgb(184, 128, 96))
                    paint.color = Color.rgb(42, 108, 202)
                    canvas.drawRect(32f, 0f, 64f, height.toFloat(), paint)
                    // Contrast at one quarter scale. A single bilinear sample would
                    // take just the two bright middle columns of each stripe.
                    for (x in 36 until 44) {
                        paint.color = Color.rgb(42, if (x % 4 in 1..2) 156 else 60, 202)
                        canvas.drawRect(x.toFloat(), 0f, (x + 1).toFloat(), height.toFloat(), paint)
                    }
                    for (x in 64 until width) {
                        val delta = if (x % 2 == 0) -8 else 8
                        paint.color = Color.rgb(184 + delta, 128 + delta, 96 + delta)
                        canvas.drawRect(x.toFloat(), 0f, (x + 1).toFloat(), height.toFloat(), paint)
                    }
                } finally {
                    gl.inputSurface.unlockCanvasAndPost(canvas)
                }
                drain(full)
                drain(small)
                val a = rows.remove()
                val b = rows.remove()
                check(a.size == width * 3 && b.size == width / 4 * 3) { "Unexpected render target" }
                for (i in 0..2) {
                    check(abs(a[16*3+i] - b[4*3+i]) <= 2) { "Different effect on record and preview" }
                    check(abs(a[48*3+i] - b[12*3+i]) <= 2) { "Different background on record and preview" }
                }
                val green = (40..43).sumOf { a[it * 3 + 1] } / 4
                check(abs(green - b[10*3+1]) <= 3) { "Aliased preview $green vs " + b[10*3+1] }
                return a
            }
            fun rgb(row: IntArray, x: Int) = row.slice(x*3 until x*3+3).toString()
            val first = render(original)
            val source = render(original)
            check(abs(source[48] - 184) <= 2 && abs(source[49] - 128) <= 2 && abs(source[50] - 96) <= 2) {
                "source pixels: first=" + rgb(first,16) + " second=" + rgb(source,16) +
                    " blue=" + rgb(source,48) + " striped=" + rgb(source,80)
            }
            val bright = render(original.copy(beautyBright = 100))
            val rosy = render(original.copy(beautyRosy = 100))
            val smooth = render(original.copy(beautySmooth = 100))
            check(source.contentEquals(render(CamSettings()))) { "Disabled beauty changed pixels" }
            val again = render(original)
            check(source.contentEquals(again)) { "Returning to original did not clear the effect" }
            check(bright[49] >= source[49] + 12) { "Missing brightness response" }
            check(rosy[48] >= source[48] + 10 && rosy[49] < source[49]) { "Missing rosy response" }
            for (output in listOf(bright, rosy, smooth)) {
                for (i in 144..146) check(abs(source[i] - output[i]) <= 2) { "Blue background changed" }
            }
            fun contrast(row: IntArray) = abs(row[80*3] - row[81*3])
            check(contrast(source) >= 12 && contrast(smooth) < contrast(source) * 0.78) { "Missing smoothing " + contrast(source) + " -> " + contrast(smooth) }
            check(abs(smooth[31*3] - source[31*3]) <= 3) { "Bleed at high-contrast edge" }
            return "PASS dual output, skin green " + source[49] + "->" + bright[49] +
                ", red " + source[48] + "->" + rosy[48] + ", local contrast " + contrast(source) +
                "->" + contrast(smooth) + ", background stable, zero settings restored"
        } finally {
            relay?.release()
            small.close()
            full.close()
        }
    }
}
