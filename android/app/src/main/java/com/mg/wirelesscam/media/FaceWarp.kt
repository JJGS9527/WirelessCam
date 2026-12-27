package com.mg.wirelesscam.media

import com.mg.wirelesscam.core.CamSettings
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.FloatBuffer
import java.nio.ShortBuffer
import kotlin.math.abs
import kotlin.math.max
import kotlin.math.min
import kotlin.math.sqrt

/** Positions in the unmirrored analysis image, top-left origin, in square pixels. */
internal data class FacePoint(val x: Float, val y: Float) {
    operator fun plus(b: FacePoint) = FacePoint(x + b.x, y + b.y)
    operator fun minus(b: FacePoint) = FacePoint(x - b.x, y - b.y)
    operator fun times(f: Float) = FacePoint(x * f, y * f)
    fun length() = sqrt(x * x + y * y)
    fun distance(b: FacePoint) = (this - b).length()
    fun mix(b: FacePoint, f: Float) = this + (b - this) * f
}

/** Only the anchors needed to render the effect survive an inference call. */
internal data class FacePose(
    val leftEye: FacePoint, val rightEye: FacePoint,
    val leftWidth: Float, val rightWidth: Float,
    val leftJaw: FacePoint, val rightJaw: FacePoint,
    val nose: FacePoint, val noseWidth: Float,
    val chin: FacePoint, val lipGap: Float,
    val centre: FacePoint, val width: Float, val height: Float,
) {
    fun blend(b: FacePose, f: Float): FacePose {
        fun lerp(a: Float, v: Float) = a + (v - a) * f
        return FacePose(
            leftEye.mix(b.leftEye, f), rightEye.mix(b.rightEye, f),
            lerp(leftWidth, b.leftWidth), lerp(rightWidth, b.rightWidth),
            leftJaw.mix(b.leftJaw, f), rightJaw.mix(b.rightJaw, f),
            nose.mix(b.nose, f), lerp(noseWidth, b.noseWidth),
            chin.mix(b.chin, f), lerp(lipGap, b.lipGap),
            centre.mix(b.centre, f), lerp(width, b.width), lerp(height, b.height),
        )
    }

    companion object {
        /** Indices refer to the 468 point MediaPipe Face Mesh. Ignore unreliable profiles. */
        fun fromMesh(xy: FloatArray, imageWidth: Int, imageHeight: Int): FacePose? {
            fun p(i: Int) = FacePoint(xy[2 * i], xy[2 * i + 1])
            val le = (p(33) + p(133) + p(159) + p(145)) * .25f
            val re = (p(362) + p(263) + p(386) + p(374)) * .25f
            val lw = p(33).distance(p(133))
            val rw = p(362).distance(p(263))
            val top = p(10)
            val chin = p(152)
            val width = p(234).distance(p(454))
            val height = chin.distance(top)
            val eyeDistance = le.distance(re)
            val mid = (top + chin) * .5f
            val nose = (p(98) + p(327)) * .5f
            val noseWidth = p(98).distance(p(327))
            val gap = p(17).distance(chin)
            val axis = re - le
            val vertical = chin - top
            if (width < 24f || height < 30f || !width.isFinite() || !height.isFinite() ||
                width / height !in .42f..1.18f || eyeDistance / width !in .25f.. .76f ||
                min(lw, rw) < .42f * max(lw, rw) || min(lw, rw) < width * .065f ||
                noseWidth / width !in .085f.. .43f || gap / height !in .055f.. .4f ||
                axis.x * vertical.y - axis.y * vertical.x < .65f * eyeDistance * height
            ) return null
            // A cropped-out feature should not tug at the border of the picture.
            for (v in arrayOf(le, re, nose, chin, mid)) {
                if (v.x !in 0f..imageWidth.toFloat() || v.y !in 0f..imageHeight.toFloat()) return null
            }
            return FacePose(
                le, re, lw, rw,
                p(58).mix(p(172), .4f), p(288).mix(p(397), .4f),
                nose.mix(p(4), .24f), noseWidth, chin, gap, mid, width, height,
            )
        }
    }
}

/** Attenuate a lost face within 300 ms, including the sample and inference time. */
internal fun faceStrength(ageNs: Long): Float = when {
    ageNs < 0L -> 0f
    ageNs <= 145_000_000L -> 1f
    else -> ((300_000_000L - ageNs) / 155_000_000f).coerceIn(0f, 1f)
}

/** A short, motion-adaptive low pass filter. Do not interpolate between different faces. */
internal class FaceSmoother {
    private var previous: FacePose? = null
    private var time = 0L

    fun reset() { previous = null }

    fun accept(face: FacePose, now: Long): FacePose {
        val old = previous
        val result = if (old == null || now - time !in 1L..240_000_000L) face else {
            val d = max(face.nose.distance(old.nose), face.chin.distance(old.chin)) / max(face.width, 1f)
            val mix = (.42f + 7f * d).coerceAtMost(1f)
            if (mix > .98f) face else old.blend(face, mix)
        }
        time = now
        previous = result
        return result
    }
}

/**
 * Inverse map in the face's own left/right and up/down axes. Each brush has
 * compact support and zero slope at its edge. All four effects start from the
 * same destination point, so the order in which sliders move is immaterial.
 */
internal class FaceWarp(private val face: FacePose, levels: CamSettings, strength: Float) {
    private val axis = (face.rightEye - face.leftEye) * (1f / face.rightEye.distance(face.leftEye))
    private val slim = levels.beautySlim * .00049f * face.width * strength
    private val eyes = levels.beautyEyes * .0027f * strength
    private val nose = levels.beautyNose * .0036f * strength
    private val chin = levels.beautyChin * .00265f * face.lipGap * strength
    private val jawX = 1f / (.285f * face.width)
    private val jawY = 1f / (.305f * face.height)
    private val noseX = 1f / (1.08f * face.noseWidth)
    private val noseY = 1f / (.195f * face.height)
    private val chinX = 1f / (.32f * face.width)
    private val chinY = 1f / face.lipGap

    private fun weight(x: Float, y: Float): Float {
        val w = 1f - x * x - y * y
        return if (w > 0f) w * w else 0f
    }

    private fun ellipse(x: Float, y: Float, at: FacePoint, sx: Float, sy: Float): Float {
        val dx = x - at.x
        val dy = y - at.y
        return weight((dx * axis.x + dy * axis.y) * sx, (-dx * axis.y + dy * axis.x) * sy)
    }

    /** Writes source coordinates to [out] without allocating inside the vertex loop. */
    fun sample(x: Float, y: Float, out: FloatArray) {
        var horizontal = 0f
        var vertical = 0f
        if (slim != 0f) {
            horizontal = slim * (ellipse(x, y, face.rightJaw, jawX, jawY) -
                ellipse(x, y, face.leftJaw, jawX, jawY))
        }
        if (nose != 0f) {
            val dx = (x - face.nose.x) * axis.x + (y - face.nose.y) * axis.y
            horizontal += nose * dx * ellipse(x, y, face.nose, noseX, noseY)
        }
        if (chin != 0f) vertical = -chin * ellipse(x, y, face.chin, chinX, chinY)
        var sx = x + horizontal * axis.x - vertical * axis.y
        var sy = y + horizontal * axis.y + vertical * axis.x
        if (eyes != 0f) {
            val l = eyes * ellipse(x, y, face.leftEye, 1f / face.leftWidth, 1.3f / face.leftWidth)
            val r = eyes * ellipse(x, y, face.rightEye, 1f / face.rightWidth, 1.3f / face.rightWidth)
            sx -= (x - face.leftEye.x) * l + (x - face.rightEye.x) * r
            sy -= (y - face.leftEye.y) * l + (y - face.rightEye.y) * r
        }
        out[0] = sx
        out[1] = sy
    }
}

/** Dense only around the head. The outer ring covers the rest of a 4K frame with unchanged UVs. */
internal class FaceGrid {
    private val steps = 72
    private val side = steps + 3
    private val values = FloatArray(side * side * 4)
    private val uv = FloatArray(2)
    val vertices: FloatBuffer = ByteBuffer.allocateDirect(values.size * 4).order(ByteOrder.nativeOrder()).asFloatBuffer()
    val indices: ShortBuffer = ByteBuffer.allocateDirect((side - 1) * (side - 1) * 12)
        .order(ByteOrder.nativeOrder()).asShortBuffer().apply {
            for (r in 0 until side - 1) for (c in 0 until side - 1) {
                val i = r * side + c
                put(i.toShort()).put((i + 1).toShort()).put((i + side).toShort())
                put((i + 1).toShort()).put((i + 1 + side).toShort()).put((i + side).toShort())
            }
            position(0)
        }

    fun update(pose: FacePose, levels: CamSettings, strength: Float, w: Float, h: Float) {
        val warp = FaceWarp(pose, levels, strength)
        val r = max(pose.width, pose.height) * .94f
        val x0 = max(0f, pose.centre.x - r)
        val y0 = max(0f, pose.centre.y - r)
        val dx = (min(w, pose.centre.x + r) - x0) / steps
        val dy = (min(h, pose.centre.y + r) - y0) / steps
        val edge = 1f / (.12f * pose.width)
        var i = 0
        for (row in 0 until side) {
            val y = when (row) { 0 -> 0f; side - 1 -> h; else -> y0 + (row - 1) * dy }
            for (col in 0 until side) {
                val x = when (col) { 0 -> 0f; side - 1 -> w; else -> x0 + (col - 1) * dx }
                val t = (min(min(x, w - x), min(y, h - y)) * edge).coerceIn(0f, 1f)
                val a = t * t * (3f - 2f * t)
                warp.sample(x, y, uv)
                values[i++] = x * 2f / w - 1f
                values[i++] = 1f - y * 2f / h
                values[i++] = (x + a * (uv[0] - x)) / w
                values[i++] = 1f - (y + a * (uv[1] - y)) / h
            }
        }
        vertices.position(0)
        vertices.put(values)
        vertices.position(0)
    }
}
