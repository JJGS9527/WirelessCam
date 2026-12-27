package com.mg.wirelesscam.media

import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.core.FrameRatio

/**
 * Two independent angles. [source] corrects gravity for tracking and [output] is
 * the display rotation sent to the PC and MP4 muxer. The relay applies the
 * difference to the actual pixels BEFORE compression. Both surfaces share one
 * immutable plan, including while a take is locked.
 */
data class CaptureFraming(
    val source: Int = 0,
    val mode: String = CamSettings.FRAME_AUTO,
    val fit: String = CamSettings.FRAME_FILL,
    val flip: String = CamSettings.FLIP_NONE,
    val ratio: String = FrameRatio.NATIVE,
) {
    val output: Int = when (FrameRatio.mode(ratio, mode)) {
        CamSettings.FRAME_LANDSCAPE -> 0
        CamSettings.FRAME_PORTRAIT -> 90
        else -> source
    }
    val turn = (source - output + 360) % 360
    val cross = turn % 180 != 0
    val contain = fit == CamSettings.FRAME_FIT
    val flipAxis = when (flip) {
        CamSettings.FLIP_HORIZONTAL -> TexMatrix.axisFor(true, output)
        CamSettings.FLIP_VERTICAL -> TexMatrix.axisFor(false, output)
        else -> TexMatrix.FLIP_NONE
    }

    /**
     * Clip coordinates are centred, with positive Y upwards. The screen and
     * focus positions are measured downwards. Rotating a 16:9 sensor into
     * another 16:9 texture requires two aspect corrections, not one.
     */
    fun projection(inW: Int, inH: Int, outW: Int = inW, outH: Int = inH): Projection {
        require(inW > 0 && inH > 0 && outW > 0 && outH > 0)
        val inputAspect = if (cross) inH.toDouble() / inW else inW.toDouble() / inH
        val x = inputAspect * outH / outW
        val sx = if (contain) minOf(1.0, x) else maxOf(1.0, x)
        val sy = if (contain) minOf(1.0, 1 / x) else maxOf(1.0, 1 / x)
        return Projection(turn, sx, sy, flipAxis)
    }

    class Projection(val turn: Int, val sx: Double, val sy: Double, val flipAxis: Int) {
        val bars = sx < .99999 || sy < .99999
        val swap = turn % 180 != 0
        // Row-major clip transform (GL's Y axis points up).
        val xx = when (turn) { 0 -> sx; 180 -> -sx; else -> 0.0 }.toFloat()
        val xy = when (turn) { 90 -> sx; 270 -> -sx; else -> 0.0 }.toFloat()
        val yx = when (turn) { 90 -> -sy; 270 -> sy; else -> 0.0 }.toFloat()
        val yy = when (turn) { 0 -> sy; 180 -> -sy; else -> 0.0 }.toFloat()

        /** Inverse of the GPU transform. A tap in a letterbox is not a focus target. */
        fun sensor(nx: Double, ny: Double): Pair<Double, Double>? {
            val u = (nx - .5) / sx * (if (flipAxis == TexMatrix.FLIP_S) -1 else 1) + .5
            val v = (ny - .5) / sy * (if (flipAxis == TexMatrix.FLIP_T) -1 else 1) + .5
            if (u !in -1e-7..1.0000001 || v !in -1e-7..1.0000001) return null
            val x = u.coerceIn(0.0, 1.0)
            val y = v.coerceIn(0.0, 1.0)
            return when (turn) {
                90 -> y to 1 - x
                180 -> 1 - x to 1 - y
                270 -> 1 - y to x
                else -> x to y
            }
        }
    }
}
