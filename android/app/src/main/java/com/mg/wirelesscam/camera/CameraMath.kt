package com.mg.wirelesscam.camera

import kotlin.math.exp
import kotlin.math.ln
import kotlin.math.max
import kotlin.math.min

/** Rectangles are IntArray(left, top, right, bottom) in sensor active-array coordinates. */
object ZoomMath {
    /** Centred crop for digital zoom [z] (at least 1) on an active array of [w] x [h]. */
    fun crop(w: Int, h: Int, z: Double): IntArray {
        val zz = max(1.0, z)
        val cw = (w / zz).toInt()
        val ch = (h / zz).toInt()
        val l = (w - cw) / 2
        val t = (h - ch) / 2
        return intArrayOf(l, t, l + cw, t + ch)
    }

    /** The part of [crop] that a stream with aspect ratio [aw]:[ah] actually shows (centre crop). */
    fun visibleArea(crop: IntArray, aw: Int, ah: Int): IntArray {
        val cw = (crop[2] - crop[0]).toDouble()
        val ch = (crop[3] - crop[1]).toDouble()
        val target = aw.toDouble() / ah
        var vw = cw
        var vh = ch
        if (cw / ch > target) vw = ch * target else vh = cw / target
        val l = crop[0] + (cw - vw) / 2
        val t = crop[1] + (ch - vh) / 2
        return intArrayOf(l.toInt(), t.toInt(), (l + vw).toInt(), (t + vh).toInt())
    }

    /**
     * A square metering region around point ([nx], [ny]) given as fractions of the preview image,
     * whose visible area is [visible]. Half the side is [frac] of the visible width. The result is
     * clamped to the active array [w] x [h].
     */
    fun meteringRect(visible: IntArray, nx: Double, ny: Double, frac: Double, w: Int, h: Int): IntArray {
        val vw = visible[2] - visible[0]
        val vh = visible[3] - visible[1]
        val cx = visible[0] + nx.coerceIn(0.0, 1.0) * vw
        val cy = visible[1] + ny.coerceIn(0.0, 1.0) * vh
        val half = max(8.0, frac * vw)
        val l = max(0, (cx - half).toInt())
        val t = max(0, (cy - half).toInt())
        val r = min(w - 1, (cx + half).toInt())
        val b = min(h - 1, (cy + half).toInt())
        return intArrayOf(l, t, max(l + 1, r), max(t + 1, b))
    }
}

object WbMath {
    /** Red and blue white-balance gains (green = 1) the camera used at colour temperature [kelvin]. */
    data class Point(val kelvin: Int, val r: Double, val b: Double)

    /**
     * Red and blue gains for [kelvin]. ln(gain) is interpolated linearly in mired (1e6 / K) between
     * the calibration [points]; outside them the nearest segment is extended.
     */
    fun gains(kelvin: Int, points: List<Point>): DoubleArray {
        require(points.size >= 2) { "need at least two calibration points" }
        val pts = points.sortedBy { 1e6 / it.kelvin }
        val m = 1e6 / kelvin
        var i = 0
        while (i < pts.size - 2 && m > 1e6 / pts[i + 1].kelvin) i++
        val a = pts[i]
        val b = pts[i + 1]
        val ma = 1e6 / a.kelvin
        val mb = 1e6 / b.kelvin
        val t = (m - ma) / (mb - ma)
        val r = exp(ln(a.r) + t * (ln(b.r) - ln(a.r)))
        val bl = exp(ln(a.b) + t * (ln(b.b) - ln(a.b)))
        return doubleArrayOf(r, bl)
    }

    /** Index of the calibration point closest to [kelvin] in mired. */
    fun nearest(kelvin: Int, points: List<Point>): Int {
        val m = 1e6 / kelvin
        return points.indices.minByOrNull { kotlin.math.abs(1e6 / points[it].kelvin - m) } ?: 0
    }
}

/** Orientation that makes photos and videos upright, for the back camera. */
object Orientation {
    /** [deviceDegrees] from OrientationEventListener, snapped to 0/90/180/270. */
    fun snap(deviceDegrees: Int): Int = ((deviceDegrees + 45) / 90 * 90) % 360

    fun forBackCamera(sensorOrientation: Int, deviceDegrees: Int): Int = (sensorOrientation + snap(deviceDegrees)) % 360

    /**
     * The EXIF orientation that shows the same photo mirrored left-right, for EXIF orientation [o]
     * (1 normal, 2 mirrored, 3 turned 180°, 4 mirrored top-bottom, 5 transposed, 6 turned 90°
     * clockwise, 7 transversed, 8 turned 270° clockwise; 0 = unknown, treated as 1).
     */
    fun mirroredExif(o: Int): Int = when (o) {
        2 -> 1
        3 -> 4
        4 -> 3
        5 -> 6
        6 -> 5
        7 -> 8
        8 -> 7
        else -> 2
    }

    /** The EXIF orientation that shows the same photo mirrored top-bottom, for EXIF orientation [o]. */
    fun flippedExif(o: Int): Int = when (o) {
        2 -> 3
        3 -> 2
        4 -> 1
        5 -> 8
        6 -> 7
        7 -> 6
        8 -> 5
        else -> 4
    }
}
