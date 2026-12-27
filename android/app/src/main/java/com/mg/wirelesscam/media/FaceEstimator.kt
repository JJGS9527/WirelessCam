package com.mg.wirelesscam.media

import android.content.res.AssetManager
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.PorterDuff
import java.io.Closeable
import java.nio.ByteBuffer
import java.nio.ByteOrder
import kotlin.math.abs
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.exp
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sin
import org.tensorflow.lite.Interpreter

/**
 * Standalone CPU inference, no Play Services or cloud calls. Both models come from
 * MediaPipe (assets/face/NOTICE.txt). All objects here belong to the analysis thread.
 * The detector finds a face on acquisition. Subsequent frames refine the preceding
 * crop with the landmark model, and reacquire when confidence drops.
 */
internal class FaceEstimator(assets: AssetManager) : Closeable {
    private val detector = Network(assets, "face_detection_short_range", 128, 896 * 16, 896)
    private val mesh = try {
        Network(assets, "face_landmark", 192, 468 * 3, 1)
    } catch (e: Throwable) {
        detector.close()
        throw e
    }
    private var lastCrop: Crop? = null
    private var lastTime = 0L
    private var lastRotation = -1
    private val coords = FloatArray(468 * 2)
    private val smoother = FaceSmoother()

    override fun close() {
        detector.close()
        mesh.close()
    }

    fun reset() {
        lastCrop = null
        smoother.reset()
    }

    /** Map the unit square of either network to the original, unrotated sensor image. */
    private class Crop(val x: Float, val y: Float, val side: Float, val angle: Float) {
        val c = cos(angle)
        val s = sin(angle)
        fun toX(u: Float, v: Float) = x + side * (c * (u - .5f) - s * (v - .5f))
        fun toY(u: Float, v: Float) = y + side * (s * (u - .5f) + c * (v - .5f))
    }

    private class Network(assets: AssetManager, name: String, val n: Int, numValues: Int, numScores: Int) : Closeable {
        private val model: Interpreter
        private val patch = Bitmap.createBitmap(n, n, Bitmap.Config.ARGB_8888)
        private val canvas = Canvas(patch)
        private val paint = Paint(Paint.FILTER_BITMAP_FLAG)
        private val pixels = IntArray(n * n)
        private val rgb = FloatArray(pixels.size * 3)
        private val input = floats(rgb.size)
        val values = floats(numValues)
        val scores = floats(numScores)
        private val inputs: Array<Any> = arrayOf(input)
        private val outputs: Map<Int, Any>

        init {
            val bytes = assets.open("face/" + name + ".tflite").use { it.readBytes() }
            val file = ByteBuffer.allocateDirect(bytes.size).order(ByteOrder.nativeOrder())
            file.put(bytes).rewind()
            model = Interpreter(file, Interpreter.Options().setNumThreads(2).setUseXNNPACK(true))
            try {
                check(model.getInputTensor(0).numElements() == rgb.size)
                val data = (0 until model.outputTensorCount).single { model.getOutputTensor(it).numElements() == numValues }
                val conf = (0 until model.outputTensorCount).single { model.getOutputTensor(it).numElements() == numScores }
                outputs = mapOf(data to values, conf to scores)
            } catch (e: Throwable) {
                model.close()
                throw e
            }
        }

        private fun floats(count: Int) = ByteBuffer.allocateDirect(count * 4).order(ByteOrder.nativeOrder()).asFloatBuffer()

        fun run(source: Bitmap, region: Crop, mean: Float, scale: Float) {
            canvas.drawColor(Color.BLACK, PorterDuff.Mode.SRC)
            canvas.save()
            canvas.translate(n / 2f, n / 2f)
            canvas.scale(n / region.side, n / region.side)
            canvas.rotate(-region.angle * (180f / Math.PI.toFloat()))
            canvas.translate(-region.x, -region.y)
            canvas.drawBitmap(source, 0f, 0f, paint)
            canvas.restore()
            patch.getPixels(pixels, 0, n, 0, 0, n, n)
            var i = 0
            for (p in pixels) {
                rgb[i++] = ((p shr 16 and 255) - mean) * scale
                rgb[i++] = ((p shr 8 and 255) - mean) * scale
                rgb[i++] = ((p and 255) - mean) * scale
            }
            input.rewind()
            input.put(rgb).rewind()
            values.rewind()
            scores.rewind()
            model.runForMultipleInputsOutputs(inputs, outputs)
        }

        override fun close() {
            model.close()
            patch.recycle()
        }
    }

    // Short-range BlazeFace uses 2 anchors at each 16x16 position and 6 at each 8x8 position.
    private fun box(i: Int, k: Int): Float {
        val fine = i < 512
        val grid = if (fine) 16 else 8
        val cell = if (fine) i / 2 else (i - 512) / 6
        val offset = detector.values.get(i * 16 + k) / 128f
        return when (k) {
            0 -> offset + (cell % grid + .5f) / grid
            1 -> offset + (cell / grid + .5f) / grid
            else -> offset
        }
    }

    private fun findFace(src: Bitmap, rotation: Int): Crop? {
        val region = Crop(src.width * .5f, src.height * .5f, max(src.width, src.height).toFloat(),
            -rotation * (Math.PI.toFloat() / 180f))
        detector.run(src, region, 127.5f, 1f / 127.5f)
        // Rank confident proposals by size, with a mild preference for the centre.
        var best = -1
        var rank = 0f
        for (i in 0 until 896) {
            val score = detector.scores.get(i)
            if (score < .53f) continue // sigmoid(.53) = .63
            val size = box(i, 2)
            val offset = abs(box(i, 0) - .5f) + abs(box(i, 1) - .5f)
            val weight = size * (1f - offset * .32f) / (1f + exp(-score))
            if (weight > rank && size in .055f..1.1f) {
                rank = weight
                best = i
            }
        }
        if (best < 0) return null

        // Weighted local suppression merges overlapping proposals for this face only.
        val bx = box(best, 0)
        val by = box(best, 1)
        val radius = box(best, 2) * .28f
        val merged = FloatArray(8)
        var sum = 0f
        for (i in 0 until 896) {
            val logit = detector.scores.get(i)
            if (logit < 0f || abs(bx - box(i, 0)) > radius || abs(by - box(i, 1)) > radius ||
                abs(box(best, 2) - box(i, 2)) > radius * 1.5f) continue
            val wt = 1f / (1f + exp(-logit))
            sum += wt
            for (k in 0..7) merged[k] += box(i, k) * wt
        }
        if (sum <= 0f) return null
        val u = merged[0] / sum
        val v = merged[1] / sum
        val side = max(merged[2], merged[3]) * region.side * 1.5f / sum
        val angle = atan2(merged[7] - merged[5], merged[6] - merged[4])
        return Crop(region.toX(u, v), region.toY(u, v), side, region.angle + angle)
    }

    fun locate(src: Bitmap, rotation: Int, now: Long): FacePose? {
        if (rotation != lastRotation || now - lastTime !in 1..320_000_000L) reset()
        lastTime = now
        lastRotation = rotation
        val region = lastCrop ?: findFace(src, rotation) ?: return null
        lastCrop = null
        mesh.run(src, region, 0f, 1f / 255f)
        if (mesh.scores.get(0) < .62f) return null // face presence logit
        var left = 1f
        var top = 1f
        var right = 0f
        var bottom = 0f
        for (i in 0 until 468) {
            val u = mesh.values.get(3 * i) / 192f
            val v = mesh.values.get(3 * i + 1) / 192f
            if (!u.isFinite() || !v.isFinite()) return null
            coords[2 * i] = region.toX(u, v)
            coords[2 * i + 1] = region.toY(u, v)
            left = min(left, u)
            top = min(top, v)
            right = max(right, u)
            bottom = max(bottom, v)
        }
        val face = FacePose.fromMesh(coords, src.width, src.height) ?: return null
        val u = (left + right) * .5f
        val v = (top + bottom) * .5f
        val dir = face.rightEye - face.leftEye
        val side = max(right - left, bottom - top) * region.side * 1.5f
        if (side < 32 || side > 1.7f * max(src.width, src.height)) return null
        lastCrop = Crop(region.toX(u, v), region.toY(u, v), side, atan2(dir.y, dir.x))
        return smoother.accept(face, now)
    }
}
