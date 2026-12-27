package com.mg.wirelesscam.media

import kotlin.math.abs

/** Texture-matrix math for the GL relay (plain Kotlin, unit-tested). */
object TexMatrix {
    /**
     * [m] is a SurfaceTexture transform matrix (column-major 4x4: crop, GL's vertical flip and the
     * buffer's transform). The camera tags its buffers with the sensor orientation so that a
     * preview on a portrait screen comes out upright; drawing with [m] would therefore turn the
     * picture and squeeze it into the landscape encoder. The computer wants the picture as the
     * sensor delivers it (it turns it by `rotation` itself), so this returns [m] without the
     * buffer's rotation and flips: only the crop and the vertical flip remain.
     *
     * [m] = FlipV * Crop * X, where X turns or flips the unit square about its centre. The crop
     * only scales by positive factors, so the signs of [m]'s 2x2 part give X; the result is
     * [m] * X⁻¹. A matrix of any other shape is returned unchanged.
     */
    fun withoutOrientation(m: FloatArray): FloatArray {
        fun sgn(v: Float) = if (abs(v) < 1e-3f) 0 else if (v > 0) 1 else -1
        // X's 2x2 part, undoing the vertical flip (rows: s', t').
        val x00 = sgn(m[0])
        val x01 = sgn(m[4])
        val x10 = -sgn(m[1])
        val x11 = -sgn(m[5])
        val det = x00 * x11 - x01 * x10
        if (abs(det) != 1 || (x00 != 0 && x01 != 0) || (x10 != 0 && x11 != 0)) return m.copyOf()
        // X⁻¹ = transpose (an orthogonal matrix), about the centre (0.5, 0.5).
        val a00 = x00.toFloat()
        val a01 = x10.toFloat()
        val a10 = x01.toFloat()
        val a11 = x11.toFloat()
        val b0 = 0.5f - 0.5f * (a00 + a01)
        val b1 = 0.5f - 0.5f * (a10 + a11)
        val out = m.copyOf()
        out[0] = m[0] * a00 + m[4] * a10
        out[1] = m[1] * a00 + m[5] * a10
        out[4] = m[0] * a01 + m[4] * a11
        out[5] = m[1] * a01 + m[5] * a11
        out[12] = m[0] * b0 + m[4] * b1 + m[12]
        out[13] = m[1] * b0 + m[5] * b1 + m[13]
        return out
    }

    /** Where [m] takes texture coordinate ([s], [t]): {s', t'}. */
    fun apply(m: FloatArray, s: Float, t: Float): FloatArray =
        floatArrayOf(m[0] * s + m[4] * t + m[12], m[1] * s + m[5] * t + m[13])

    const val FLIP_NONE = 0

    /** Mirror the drawn picture left-right (along its own x axis). */
    const val FLIP_S = 1

    /** Mirror the drawn picture top-bottom. */
    const val FLIP_T = 2

    /** [m] drawing a picture mirrored along [axis]: it samples at m(1 - s, t) or m(s, 1 - t). */
    fun flipped(m: FloatArray, axis: Int): FloatArray {
        if (axis != FLIP_S && axis != FLIP_T) return m
        val out = m.copyOf()
        val c = if (axis == FLIP_S) 0 else 4  // column of the mirrored coordinate
        out[c] = -m[c]
        out[c + 1] = -m[c + 1]
        out[12] = m[c] + m[12]
        out[13] = m[c + 1] + m[13]
        return out
    }

    /**
     * The mirror of the picture as the sensor delivers it that flips it left-right ([horizontal])
     * or top-bottom as seen after turning it clockwise by [rotation] degrees (how photos, videos
     * and the computer show it).
     */
    fun axisFor(horizontal: Boolean, rotation: Int): Int {
        val turned = rotation == 90 || rotation == 270
        return if (horizontal != turned) FLIP_S else FLIP_T
    }

    /** Whether [m] turns the picture by 90 or 270 degrees. */
    fun swapsAxes(m: FloatArray): Boolean = abs(m[0]) < 1e-3f && abs(m[5]) < 1e-3f
}
