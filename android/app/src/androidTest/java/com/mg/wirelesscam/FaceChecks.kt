package com.mg.wirelesscam

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.PixelFormat
import android.graphics.Rect
import android.media.ImageReader
import android.opengl.GLES20
import android.os.Build
import android.os.SystemClock
import com.mg.wirelesscam.media.GlRelay
import com.mg.wirelesscam.media.TexMatrix
import java.nio.ByteBuffer
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong
import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.media.FaceEstimator
import com.mg.wirelesscam.media.FacePoint
import com.mg.wirelesscam.media.FacePose
import com.mg.wirelesscam.media.FaceWarp
import kotlin.math.abs

/** Runs in the separate faceqa package with an unmodified public-domain NASA test photograph. */
internal class FaceChecks(private val target: Context, private val test: Context) {
    private val photo = test.assets.open("astronaut.png").use { BitmapFactory.decodeStream(it) }
    private val base = CamSettings(beautyEnabled = true, beautySmooth = 0, beautyBright = 0, beautyRosy = 0)

    fun run(): String {
        check(target.packageName == "com.mg.wirelesscam.faceqa")
        val sizes = mutableListOf<Int>()
        val times = mutableListOf<Long>()
        FaceEstimator(target.assets).use { estimator ->
            for (rotation in listOf(0, 90, 180, 270)) {
                val sample = chart(rotation)
                val pose = checkNotNull(estimator.locate(sample, rotation, System.nanoTime())) {
                    "No face under rotation $rotation"
                }
                sizes.add(pose.width.toInt())
                checkWarp(pose)
                repeat(5) {
                    val begin = SystemClock.elapsedRealtime()
                    val next = checkNotNull(estimator.locate(sample, rotation, System.nanoTime()))
                    times.add(SystemClock.elapsedRealtime() - begin)
                    check(next.nose.distance(pose.nose) < pose.width * .085f) { "Unstable landmark" }
                }
                sample.recycle()
            }
            val blank = Bitmap.createBitmap(384, 216, Bitmap.Config.ARGB_8888)
            blank.eraseColor(Color.GRAY)
            check(estimator.locate(blank, 270, System.nanoTime()) == null) { "Stale face" }
            blank.recycle()
        }
        val pixels = surfaces()
        return "PASS face detector and four local effects; rotations=$sizes medianMs=" + times.sorted()[times.size / 2] + " " + pixels
    }

    private fun chart(rotation: Int): Bitmap {
        val sample = Bitmap.createBitmap(384, 216, Bitmap.Config.ARGB_8888)
        val c = Canvas(sample)
        c.drawColor(Color.DKGRAY)
        c.translate(192f, 108f)
        c.rotate(-rotation.toFloat())
        c.drawBitmap(photo, -224f, -125f, Paint(Paint.FILTER_BITMAP_FLAG))
        return sample
    }

    /** Actual camera relay, raw analysis reader and both EGL outputs. Never save the input or output. */
    private fun surfaces(): String {
        val chart = chart(0)
        val pose = FaceEstimator(target.assets).use { checkNotNull(it.locate(chart, 0, System.nanoTime())) }
        val large = ImageReader.newInstance(768, 432, PixelFormat.RGBA_8888, 3)
        val small = ImageReader.newInstance(384, 216, PixelFormat.RGBA_8888, 3)
        val rec = GlRelay.Target(large.surface, 768, 432, 0)
        val prev = GlRelay.Target(small.surface, 384, 216, 0)
        val images = LinkedBlockingQueue<ByteBuffer>()
        var relay: GlRelay? = null
        try {
            // Software emulation can take seconds to return two full RGBA buffers.
            // Advance only the analysis clock by one 30 fps frame per test image.
            // Device tests, inference timing and GL watchdogs all use real time.
            val emulated = Build.HARDWARE == "ranchu" || Build.HARDWARE == "goldfish"
            val ticks = AtomicLong(1_000_000_000L)
            val clock: (() -> Long)? = if (emulated) ticks::get else null
            var slowestFrameMs = 0L
            val gl = GlRelay(768, 432, listOf(rec, prev), base, target.assets, analysisTimeNs = clock) { output ->
                val pixels = ByteBuffer.allocateDirect(output.width * output.height * 4)
                GLES20.glReadPixels(0, 0, output.width, output.height, GLES20.GL_RGBA, GLES20.GL_UNSIGNED_BYTE, pixels)
                check(GLES20.glGetError() == GLES20.GL_NO_ERROR) { "OpenGL readback failed" }
                images.add(pixels)
            }
            relay = gl
            fun render(s: CamSettings, empty: Boolean = false): List<ByteBuffer> {
                val start = SystemClock.elapsedRealtime()
                // Software EGL can exceed four seconds on its first draw after a cold start.
                val waitSeconds = if (emulated && slowestFrameMs == 0L) 15L else 4L
                if (emulated) ticks.addAndGet(33_333_333L)
                gl.beauty = s
                val c = gl.inputSurface.lockHardwareCanvas()
                try {
                    c.drawColor(Color.GRAY)
                    if (!empty) c.drawBitmap(chart, null, Rect(0, 0, 768, 432), Paint(Paint.FILTER_BITMAP_FLAG))
                } finally {
                    gl.inputSurface.unlockCanvasAndPost(c)
                }
                val frames = listOf(large, small).map {
                    val buffer = checkNotNull(images.poll(waitSeconds, TimeUnit.SECONDS)) { gl.error ?: "No GL output" }
                    val end = SystemClock.elapsedRealtime() + waitSeconds * 1000
                    while (true) {
                        val image = it.acquireLatestImage()
                        if (image != null) {
                            image.close()
                            break
                        }
                        check(SystemClock.elapsedRealtime() < end) { gl.error ?: "No analysis buffer" }
                        SystemClock.sleep(2)
                    }
                    buffer
                }
                check(gl.error == null && gl.faceStatus != "unavailable") { gl.error ?: gl.faceStatus }
                slowestFrameMs = maxOf(slowestFrameMs, SystemClock.elapsedRealtime() - start)
                return frames
            }
            val original = render(base)
            val slim = base.copy(beautySlim = 100)
            val stop = SystemClock.elapsedRealtime() + 5000
            while (gl.faceStatus != "tracking") {
                render(slim)
                check(SystemClock.elapsedRealtime() < stop) { "Analysis never acquired face " + gl.faceStatus }
                SystemClock.sleep(32)
            }
            fun difference(frame: List<ByteBuffer>, index: Int, point: FacePoint, radius: Int): Double {
                val scale = 2 - index
                val w = 384 * scale
                val h = 216 * scale
                var sum = 0L
                var count = 0
                for (y in (point.y.toInt() - radius) * scale until (point.y.toInt() + radius) * scale) {
                    for (x in (point.x.toInt() - radius) * scale until (point.x.toInt() + radius) * scale) {
                        val xx = if (index == 1 && prev.flip == TexMatrix.FLIP_S) w - 1 - x else x
                        val yy = if (index == 1 && prev.flip == TexMatrix.FLIP_T) y else h - 1 - y
                        for (k in 0..2) {
                            val a = original[index][4 * ((h - 1 - y) * w + x) + k].toInt() and 255
                            val b = frame[index][4 * (yy * w + xx) + k].toInt() and 255
                            sum += abs(a - b)
                            count++
                        }
                    }
                }
                return sum.toDouble() / count
            }
            val scores = mutableListOf<String>()
            fun checkArea(label: String, levels: CamSettings, vararg centres: FacePoint) {
                val pixels = render(levels)
                check(gl.faceStatus == "tracking") { "Lost face during " + label }
                val values = pixels.indices.map { i ->
                    val d = centres.minOf { difference(pixels, i, it, 9) }
                    val far = difference(pixels, i, FacePoint(66f, 75f), 24)
                    check(d > 1.0 && far < .55) { "$label output=$i local=$d outside=$far" }
                    d
                }
                scores += label + "=" + values.joinToString("/") { ((it * 10).toInt() / 10.0).toString() }
            }
            checkArea("slim", slim, pose.leftJaw, pose.rightJaw)
            checkArea("eyes", base.copy(beautyEyes = 100), pose.leftEye, pose.rightEye)
            checkArea("nose", base.copy(beautyNose = 100), pose.nose)
            checkArea("short", base.copy(beautyChin = -100), pose.chin)
            checkArea("long", base.copy(beautyChin = 100), pose.chin)
            prev.flip = TexMatrix.FLIP_S
            checkArea("mirrorX", slim, pose.leftJaw, pose.rightJaw)
            prev.flip = TexMatrix.FLIP_T
            checkArea("mirrorY", base.copy(beautyEyes = 100), pose.leftEye, pose.rightEye)
            prev.flip = TexMatrix.FLIP_NONE
            if (emulated) {
                // Test expiry while shaping is still ON, before the explicit reset.
                ticks.addAndGet(310_000_000L)
                render(slim, empty = true)
                check(gl.faceStatus == "searching") { "Stale face survived a 300 ms gap" }
            }
            val cleared = render(base)
            check(gl.faceStatus == "off" && cleared.indices.all { difference(cleared, it, pose.centre, 74) < .05 })
            render(slim, empty = true)
            if (emulated) ticks.addAndGet(360_000_000L) else SystemClock.sleep(360)
            render(slim, empty = true)
            check(gl.faceStatus == "searching") { "Face persisted after loss" }
            return "EGL record/preview " + scores.joinToString(",") + " reset/blank OK" +
                " syntheticClock=$emulated slowestFrameMs=$slowestFrameMs"
        } finally {
            relay?.release()
            large.close()
            small.close()
            chart.recycle()
        }
    }

    private fun checkWarp(pose: FacePose) {
        fun offset(levels: CamSettings, position: FacePoint): FacePoint {
            val pixel = FloatArray(2)
            FaceWarp(pose, levels, 1f).sample(position.x, position.y, pixel)
            return FacePoint(pixel[0], pixel[1]) - position
        }
        val axis = (pose.rightEye - pose.leftEye) * (1f / pose.rightEye.distance(pose.leftEye))
        fun horizontal(p: FacePoint) = p.x * axis.x + p.y * axis.y
        fun vertical(p: FacePoint) = -p.x * axis.y + p.y * axis.x
        val left = pose.leftEye + axis * (.35f * pose.leftWidth)
        val right = pose.rightEye + axis * (.35f * pose.rightWidth)
        val nose = pose.nose + axis * (.38f * pose.noseWidth)
        check(horizontal(offset(base.copy(beautySlim = 100), pose.leftJaw)) < -1f)
        check(horizontal(offset(base.copy(beautySlim = 100), pose.rightJaw)) > 1f)
        for (p in listOf(left, right)) check(horizontal(offset(base.copy(beautyEyes = 100), p)) < -.25f)
        check(horizontal(offset(base.copy(beautyNose = 100), nose)) > .25f)
        check(vertical(offset(base.copy(beautyChin = -100), pose.chin)) > 1f)
        check(vertical(offset(base.copy(beautyChin = 100), pose.chin)) < -1f)
        check(offset(base.copy(beautyEyes = 100), pose.chin).length() < .01f)
        check(abs(horizontal(offset(base.copy(beautyChin = 100), pose.nose))) < .01f)
    }
}
