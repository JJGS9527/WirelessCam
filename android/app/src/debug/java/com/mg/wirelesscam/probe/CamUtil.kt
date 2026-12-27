package com.mg.wirelesscam.probe

import android.annotation.SuppressLint
import android.graphics.ImageFormat
import android.graphics.Rect
import android.graphics.YuvImage
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CaptureFailure
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.TotalCaptureResult
import android.hardware.camera2.params.OutputConfiguration
import android.hardware.camera2.params.SessionConfiguration
import android.media.Image
import android.media.ImageReader
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.os.Handler
import android.os.SystemClock
import android.view.Surface
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.delay
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withTimeout
import kotlinx.coroutines.withTimeoutOrNull
import org.json.JSONObject
import java.io.File
import java.io.FileOutputStream
import java.io.IOException
import java.util.concurrent.Executor
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.atomic.AtomicReference
import kotlin.coroutines.resume
import kotlin.coroutines.resumeWithException
import kotlin.math.min

/** An opened camera device plus a way to wait for it to be fully closed. */
class Cam(val id: String, val device: CameraDevice, private val closed: CompletableDeferred<Unit>) {
    @Volatile
    var asyncError: String? = null

    suspend fun close() {
        try {
            device.close()
        } catch (_: Exception) {
        }
        withTimeoutOrNull(3000) { closed.await() }
    }
}

@SuppressLint("MissingPermission")
suspend fun CameraManager.openCam(id: String, executor: Executor): Cam {
    val closed = CompletableDeferred<Unit>()
    return suspendCancellableCoroutine { cont ->
        val cb = object : CameraDevice.StateCallback() {
            var cam: Cam? = null

            override fun onOpened(d: CameraDevice) {
                val c = Cam(id, d, closed)
                cam = c
                if (cont.isActive) cont.resume(c) else d.close()
            }

            override fun onClosed(d: CameraDevice) {
                closed.complete(Unit)
            }

            override fun onDisconnected(d: CameraDevice) {
                cam?.asyncError = "disconnected"
                d.close()
                if (cont.isActive) cont.resumeWithException(IOException("camera $id disconnected"))
            }

            override fun onError(d: CameraDevice, error: Int) {
                cam?.asyncError = "error $error"
                d.close()
                if (cont.isActive) cont.resumeWithException(IOException("camera $id onError code=$error"))
            }
        }
        try {
            openCamera(id, executor, cb)
        } catch (e: Exception) {
            if (cont.isActive) cont.resumeWithException(e)
        }
    }
}

suspend fun Cam.createSession(
    outputs: List<OutputConfiguration>,
    executor: Executor,
    type: Int = SessionConfiguration.SESSION_REGULAR,
    params: CaptureRequest? = null,
): CameraCaptureSession = suspendCancellableCoroutine { cont ->
    val cfg = SessionConfiguration(type, outputs, executor, object : CameraCaptureSession.StateCallback() {
        override fun onConfigured(s: CameraCaptureSession) {
            if (cont.isActive) cont.resume(s) else s.close()
        }

        override fun onConfigureFailed(s: CameraCaptureSession) {
            if (cont.isActive) cont.resumeWithException(IOException("onConfigureFailed"))
        }
    })
    if (params != null) cfg.sessionParameters = params
    try {
        device.createCaptureSession(cfg)
    } catch (e: Exception) {
        if (cont.isActive) cont.resumeWithException(e)
    }
}

/** Keeps the latest capture result and measures the frame rate from sensor timestamps. */
class ResultTracker : CameraCaptureSession.CaptureCallback() {
    @Volatile
    var last: TotalCaptureResult? = null
    val completed = AtomicLong()
    val failed = AtomicLong()

    @Volatile
    var lastFailureReason = -1
    private val ts = ArrayDeque<Long>()

    override fun onCaptureCompleted(session: CameraCaptureSession, request: CaptureRequest, result: TotalCaptureResult) {
        last = result
        completed.incrementAndGet()
        val t = result.get(CaptureResult.SENSOR_TIMESTAMP) ?: return
        synchronized(ts) {
            ts.addLast(t)
            while (ts.size > 120) ts.removeFirst()
        }
    }

    override fun onCaptureFailed(session: CameraCaptureSession, request: CaptureRequest, failure: CaptureFailure) {
        failed.incrementAndGet()
        lastFailureReason = failure.reason
    }

    fun reset() {
        last = null
        completed.set(0)
        failed.set(0)
        synchronized(ts) { ts.clear() }
    }

    fun fps(): Double = synchronized(ts) {
        if (ts.size < 2 || ts.last() <= ts.first()) 0.0 else (ts.size - 1) * 1e9 / (ts.last() - ts.first())
    }

    suspend fun await(timeoutMs: Long, pred: (TotalCaptureResult) -> Boolean): TotalCaptureResult? {
        val deadline = SystemClock.elapsedRealtime() + timeoutMs
        while (SystemClock.elapsedRealtime() < deadline) {
            val r = last
            if (r != null && pred(r)) return r
            delay(30)
        }
        return null
    }
}

/** A tightly packed copy of a YUV_420_888 frame (chroma planes at half resolution). */
class Frame(val w: Int, val h: Int, val y: ByteArray, val u: ByteArray, val v: ByteArray) {
    class Stats(val luma: Double, val r: Double, val g: Double, val b: Double, val sharp: Double)

    fun stats(): Stats {
        var sy = 0.0
        var sr = 0.0
        var sg = 0.0
        var sb = 0.0
        var n = 0
        val cw = w / 2
        for (row in 0 until h step 4) {
            for (col in 0 until w step 4) {
                val yy = (y[row * w + col].toInt() and 0xff).toDouble()
                val ci = (row / 2) * cw + col / 2
                val uu = (u[ci].toInt() and 0xff) - 128.0
                val vv = (v[ci].toInt() and 0xff) - 128.0
                sy += yy
                sr += (yy + 1.402 * vv).coerceIn(0.0, 255.0)
                sg += (yy - 0.344136 * uu - 0.714136 * vv).coerceIn(0.0, 255.0)
                sb += (yy + 1.772 * uu).coerceIn(0.0, 255.0)
                n++
            }
        }
        // Sharpness: variance of the Laplacian over the central half of the frame.
        var s = 0.0
        var s2 = 0.0
        var m = 0
        for (row in h / 4 + 1 until 3 * h / 4 - 1) {
            for (col in w / 4 + 1 until 3 * w / 4 - 1) {
                val i = row * w + col
                val lap = 4 * (y[i].toInt() and 0xff) - (y[i - 1].toInt() and 0xff) - (y[i + 1].toInt() and 0xff) -
                    (y[i - w].toInt() and 0xff) - (y[i + w].toInt() and 0xff)
                s += lap
                s2 += lap.toDouble() * lap
                m++
            }
        }
        val mean = if (m > 0) s / m else 0.0
        val sharp = if (m > 0) s2 / m - mean * mean else 0.0
        return Stats(sy / n, sr / n, sg / n, sb / n, sharp)
    }

    fun toJpeg(file: File, quality: Int = 85) {
        val nv21 = ByteArray(w * h * 3 / 2)
        System.arraycopy(y, 0, nv21, 0, w * h)
        var o = w * h
        for (i in 0 until (w / 2) * (h / 2)) {
            nv21[o++] = v[i]
            nv21[o++] = u[i]
        }
        val img = YuvImage(nv21, ImageFormat.NV21, w, h, null)
        FileOutputStream(file).use { img.compressToJpeg(Rect(0, 0, w, h), quality, it) }
    }

    companion object {
        fun from(img: Image): Frame {
            val w = img.width
            val h = img.height
            val y = ByteArray(w * h)
            copyPlane(img.planes[0], w, h, y)
            val cw = w / 2
            val ch = h / 2
            val u = ByteArray(cw * ch)
            val v = ByteArray(cw * ch)
            copyPlane(img.planes[1], cw, ch, u)
            copyPlane(img.planes[2], cw, ch, v)
            return Frame(w, h, y, u, v)
        }

        private fun copyPlane(p: Image.Plane, w: Int, h: Int, out: ByteArray) {
            val buf = p.buffer
            val rs = p.rowStride
            val ps = p.pixelStride
            val row = ByteArray(rs)
            for (r in 0 until h) {
                buf.position(r * rs)
                val len = min(rs, buf.remaining())
                buf.get(row, 0, len)
                if (ps == 1) {
                    System.arraycopy(row, 0, out, r * w, w)
                } else {
                    for (c in 0 until w) out[r * w + c] = row[c * ps]
                }
            }
        }
    }
}

/** YUV ImageReader that hands out a copy of the next frame on request. */
class FrameGrabber(val width: Int, val height: Int, handler: Handler) {
    val reader: ImageReader = ImageReader.newInstance(width, height, ImageFormat.YUV_420_888, 4)
    val surface: Surface get() = reader.surface
    val count = AtomicLong()
    private val pending = AtomicReference<CompletableDeferred<Frame>?>(null)

    init {
        reader.setOnImageAvailableListener({ r ->
            val img = try {
                r.acquireLatestImage()
            } catch (e: Exception) {
                null
            } ?: return@setOnImageAvailableListener
            try {
                count.incrementAndGet()
                val p = pending.getAndSet(null)
                if (p != null) {
                    try {
                        p.complete(Frame.from(img))
                    } catch (e: Exception) {
                        p.completeExceptionally(e)
                    }
                }
            } finally {
                img.close()
            }
        }, handler)
    }

    suspend fun grab(timeoutMs: Long = 3000): Frame {
        val d = CompletableDeferred<Frame>()
        pending.set(d)
        return withTimeout(timeoutMs) { d.await() }
    }

    fun close() = reader.close()
}

/**
 * A surface-input video encoder that only counts what it produces.
 * Pass [persistent] to feed it from a persistent input surface instead of its own surface.
 */
class EncoderCounter(
    val label: String,
    val mime: String,
    val w: Int,
    val h: Int,
    val fps: Int,
    bitrate: Int,
    handler: Handler,
    private val persistent: Surface? = null,
    private val monoClock: Boolean = true,
    extra: (MediaFormat) -> Unit = {},
) {
    val codec: MediaCodec = MediaCodec.createEncoderByType(mime)
    private val codecName: String = codec.name
    val surface: Surface

    @Volatile
    var keyFrames = 0

    @Volatile
    var bytes = 0L

    @Volatile
    var error: String? = null
    private val pts = ArrayList<Long>()
    private val eos = CompletableDeferred<Unit>()

    // Time from the sensor timestamp to the encoded frame being available (meaningful when the
    // camera's timestamp source is REALTIME, i.e. the same clock as elapsedRealtimeNanos).
    @Volatile
    private var latSumUs = 0L

    @Volatile
    private var latMaxUs = 0L

    init {
        val f = MediaFormat.createVideoFormat(mime, w, h)
        f.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
        f.setInteger(MediaFormat.KEY_BIT_RATE, bitrate)
        f.setInteger(MediaFormat.KEY_FRAME_RATE, fps)
        f.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
        if (fps > 30) f.setInteger(MediaFormat.KEY_OPERATING_RATE, fps)
        extra(f)
        codec.setCallback(object : MediaCodec.Callback() {
            override fun onInputBufferAvailable(c: MediaCodec, index: Int) {}

            override fun onOutputBufferAvailable(c: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
                if (info.size > 0 && (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) == 0) {
                    bytes += info.size
                    synchronized(pts) { pts.add(info.presentationTimeUs) }
                    if ((info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0) keyFrames++
                    val nowUs = if (monoClock) System.nanoTime() / 1000 else SystemClock.elapsedRealtimeNanos() / 1000
                    val lat = nowUs - info.presentationTimeUs
                    latSumUs += lat
                    if (lat > latMaxUs) latMaxUs = lat
                }
                try {
                    c.releaseOutputBuffer(index, false)
                } catch (_: Exception) {
                }
                if ((info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) eos.complete(Unit)
            }

            override fun onError(c: MediaCodec, e: MediaCodec.CodecException) {
                error = e.toString()
            }

            override fun onOutputFormatChanged(c: MediaCodec, format: MediaFormat) {}
        }, handler)
        codec.configure(f, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        surface = if (persistent != null) {
            codec.setInputSurface(persistent)
            persistent
        } else {
            codec.createInputSurface()
        }
        codec.start()
    }

    val frames: Int get() = synchronized(pts) { pts.size }

    /** Frames whose timestamps fall in [fromUs, toUs). */
    fun framesBetween(fromUs: Long, toUs: Long): Int = synchronized(pts) { pts.count { it in fromUs until toUs } }

    fun lastPts(): Long = synchronized(pts) { pts.maxOrNull() ?: -1L }

    fun summary(): JSONObject {
        val sorted = synchronized(pts) { pts.sorted() }
        val n = sorted.size
        val dur = if (n > 1) (sorted[n - 1] - sorted[0]) / 1e6 else 0.0
        var maxGap = 0L
        for (i in 1 until n) maxGap = maxOf(maxGap, sorted[i] - sorted[i - 1])
        return JSONObject()
            .put("label", label)
            .put("codec", codecName)
            .put("mime", mime)
            .put("size", "${w}x$h")
            .put("frames", n)
            .put("keyFrames", keyFrames)
            .put("fps", if (dur > 0) Math.round((n - 1) / dur * 100) / 100.0 else 0.0)
            .put("maxGapMs", Math.round(maxGap / 100.0) / 10.0)
            .put("kbps", if (dur > 0) Math.round(bytes * 8 / dur / 1000) else 0)
            .put("avgLatencyMs", if (n > 0) Math.round(latSumUs / n / 100.0) / 10.0 else 0.0)
            .put("maxLatencyMs", Math.round(latMaxUs / 100.0) / 10.0)
            .put("error", error ?: JSONObject.NULL)
    }

    /** Ends the stream cleanly (needed before reusing a persistent surface). */
    suspend fun finish() {
        try {
            codec.signalEndOfInputStream()
            withTimeoutOrNull(2000) { eos.await() }
        } catch (_: Exception) {
        }
        release()
    }

    fun release() {
        try {
            codec.stop()
        } catch (_: Exception) {
        }
        try {
            codec.release()
        } catch (_: Exception) {
        }
        if (persistent == null) surface.release()
    }
}

/** Converts camera metadata values into something JSON can hold. */
fun fmtVal(v: Any?): Any = when (v) {
    null -> JSONObject.NULL
    is Boolean, is Int, is Long, is String -> v
    is Byte -> v.toInt()
    is Float -> if (v.isFinite()) v.toDouble() else v.toString()
    is Double -> if (v.isFinite()) v else v.toString()
    is IntArray -> if (v.size <= 64) v.joinToString(",", "[", "]") else "int[${v.size}]"
    is LongArray -> if (v.size <= 64) v.joinToString(",", "[", "]") else "long[${v.size}]"
    is FloatArray -> if (v.size <= 64) v.joinToString(",", "[", "]") else "float[${v.size}]"
    is DoubleArray -> if (v.size <= 64) v.joinToString(",", "[", "]") else "double[${v.size}]"
    is ByteArray -> if (v.size <= 64) v.joinToString(",", "[", "]") else "byte[${v.size}]"
    is BooleanArray -> v.joinToString(",", "[", "]")
    is Array<*> -> if (v.size <= 64) v.joinToString(",", "[", "]") { it.toString() } else "array[${v.size}]"
    else -> v.toString()
}
