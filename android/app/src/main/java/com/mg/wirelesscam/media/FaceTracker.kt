package com.mg.wirelesscam.media

import android.content.res.AssetManager
import android.graphics.Bitmap
import android.graphics.PixelFormat
import android.media.Image
import android.media.ImageReader
import android.opengl.GLES20
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import com.mg.wirelesscam.core.AppLog
import com.mg.wirelesscam.core.CamSettings
import java.io.Closeable
import java.nio.ByteBuffer

/**
 * A small, raw EGL target. No camera stream is added, and the GL thread never
 * waits for inference or reads a full frame back from the GPU. One outstanding
 * sample at most, regardless of the video frame rate.
 */
internal class FaceTracker(private val assets: AssetManager, inW: Int, inH: Int) : Closeable {
    private data class Request(val time: Long, val rotation: Int, val epoch: Int)
    private data class Result(val request: Request, val face: FacePose, val inferenceMs: Int)

    private val width = 384
    private val height = ((inH * width + inW / 2) / inW).coerceAtLeast(1)
    private val grid = FaceGrid()
    private val reader = ImageReader.newInstance(width, height, PixelFormat.RGBA_8888, 3)
    val surface = GlRelay.Target(reader.surface, width, height, 0)
    // The API 31 AVD can return corrupt CPU planes even for a valid RGBA
    // framebuffer. Only the emulator reads the small analysis target via GLES.
    private val emulatedFrame = if (Build.HARDWARE == "ranchu" || Build.HARDWARE == "goldfish") {
        ByteBuffer.allocateDirect(width * height * 4)
    } else null
    @Volatile private var readbackReady = false
    private val thread = HandlerThread("face-mesh").apply { start() }
    private val handler = Handler(thread.looper)

    @Volatile private var pending: Request? = null
    @Volatile private var latest: Result? = null
    @Volatile private var failed = false
    @Volatile private var epoch = 0
    private var rotation = -1
    private var zoom = Double.NaN
    private var next = 0L
    private var drawn: Result? = null
    private var previousLevels: CamSettings? = null
    private var previousStrength = 0f

    // Only accessed by the inference thread.
    private var engine: FaceEstimator? = null
    private var image: Bitmap? = null
    private var compact: ByteBuffer? = null
    private var seen = -1

    var status = "searching"
        private set
    var inferenceMs = 0
        private set

    init {
        // glReadPixels starts at the bottom. Keep the analysis bitmap top-down.
        if (emulatedFrame != null) surface.flip = TexMatrix.FLIP_T
        reader.setOnImageAvailableListener({ process() }, handler)
    }

    /** GL thread. One request stays pending until the analysis thread has copied it. */
    fun beforeSwap() {
        val buffer = emulatedFrame ?: return
        buffer.clear()
        GLES20.glReadPixels(0, 0, width, height, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, buffer)
        check(GLES20.glGetError() == GLES20.GL_NO_ERROR) { "Emulator frame readback failed" }
        readbackReady = true
    }

    private fun copy(frame: Image): Bitmap {
        val pixels = image ?: Bitmap.createBitmap(width, height, Bitmap.Config.ARGB_8888).also { image = it }
        if (emulatedFrame != null) {
            check(readbackReady)
            emulatedFrame.rewind()
            pixels.copyPixelsFromBuffer(emulatedFrame)
            readbackReady = false
            return pixels
        }
        val plane = frame.planes[0]
        val source = plane.buffer
        val row = width * 4
        check(plane.pixelStride == 4 && pixels.rowBytes == row)
        if (plane.rowStride == row) {
            pixels.copyPixelsFromBuffer(source)
        } else {
            val buffer = compact ?: ByteBuffer.allocateDirect(row * height).also { compact = it }
            buffer.clear()
            val start = source.position()
            for (y in 0 until height) {
                val first = start + y * plane.rowStride
                source.limit(first + row)
                source.position(first)
                buffer.put(source)
            }
            buffer.flip()
            pixels.copyPixelsFromBuffer(buffer)
        }
        return pixels
    }

    private fun process() {
        val request = pending
        try {
            val sample = reader.acquireLatestImage()?.use {
                if (request == null || request.epoch != epoch || failed) return
                copy(it)
            } ?: return
            if (request == null) return
            val model = engine ?: FaceEstimator(assets).also { engine = it }
            if (seen != request.epoch) {
                model.reset()
                seen = request.epoch
            }
            val start = System.nanoTime()
            val face = model.locate(sample, request.rotation, request.time)
            val ms = ((System.nanoTime() - start) / 1_000_000L).toInt()
            if (face != null && request.epoch == epoch) latest = Result(request, face, ms)
        } catch (e: Throwable) {
            fail(e)
        } finally {
            if (request != null) pending = null
        }
    }

    private fun fail(e: Throwable) {
        failed = true
        AppLog.w("FaceTracker", "Face analysis disabled for this session", e)
    }

    /** GL thread. Use the same geometry for preview and recording. */
    fun mesh(levels: CamSettings?, angle: Int, now: Long): FaceGrid? {
        val active = levels != null && levels.shapeActive
        val orientation = if (active) angle else -1
        if (orientation != rotation || (active && levels!!.zoom.toDouble() != zoom)) {
            epoch++
            latest = null
            drawn = null
            previousLevels = null
            next = 0L
            rotation = orientation
            zoom = levels?.zoom?.toDouble() ?: Double.NaN
        }
        val request = pending
        if (!failed && request != null && now - request.time > 3_000_000_000L) {
            fail(IllegalStateException("No analysis frame"))
        }
        val result = latest?.takeIf { it.request.epoch == epoch }
        val strength = if (result == null) 0f else faceStrength(now - result.request.time)
        status = when {
            !active -> "off"
            failed -> "unavailable"
            strength > 0f -> "tracking"
            else -> "searching"
        }
        inferenceMs = if (status == "tracking") result?.inferenceMs ?: 0 else 0
        if (status != "tracking" || result == null || levels == null) return null
        if (result !== drawn || levels !== previousLevels || strength != previousStrength) {
            grid.update(result.face, levels, strength, width.toFloat(), height.toFloat())
            drawn = result
            previousLevels = levels
            previousStrength = strength
        }
        return grid
    }

    fun offer(now: Long, draw: (GlRelay.Target) -> Boolean) {
        if (failed || rotation < 0 || now < next || pending != null) return
        next = now + if (status == "tracking") 45_000_000L else 110_000_000L
        pending = Request(now, rotation, epoch)
        try {
            check(draw(surface)) { "Could not draw analysis target" }
        } catch (e: Throwable) {
            fail(e)
        }
    }

    /** The owner has already detached the EGL surface. */
    override fun close() {
        epoch++
        reader.setOnImageAvailableListener(null, null)
        handler.post {
            try {
                engine?.close()
            } finally {
                image?.recycle()
                reader.close()
                thread.quitSafely()
            }
        }
    }
}
