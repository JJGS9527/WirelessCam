package com.mg.wirelesscam

import com.mg.wirelesscam.camera.Orientation
import com.mg.wirelesscam.camera.WbMath
import com.mg.wirelesscam.camera.ZoomMath
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class CameraMathTest {
    // HONOR V30 main lens active array.
    private val w = 7296
    private val h = 5472

    @Test
    fun cropAtOneIsFullArray() {
        assertArrayEquals(intArrayOf(0, 0, w, h), ZoomMath.crop(w, h, 1.0))
        assertArrayEquals(intArrayOf(0, 0, w, h), ZoomMath.crop(w, h, 0.5))
    }

    @Test
    fun cropAtTwoMatchesWhatTheCameraReported() {
        // Step 1 run 1: a 2x crop came back as Rect(1824, 1368 - 5472, 4104).
        assertArrayEquals(intArrayOf(1824, 1368, 5472, 4104), ZoomMath.crop(w, h, 2.0))
    }

    @Test
    fun visibleAreaOf43CropFor169Stream() {
        val v = ZoomMath.visibleArea(intArrayOf(0, 0, w, h), 16, 9)
        assertEquals(0, v[0])
        assertEquals(w, v[2])
        assertEquals(w * 9.0 / 16, (v[3] - v[1]).toDouble(), 2.0)
        assertEquals(h / 2.0, (v[1] + v[3]) / 2.0, 2.0)
    }

    @Test
    fun meteringRectIsInsideTheArray() {
        val vis = ZoomMath.visibleArea(intArrayOf(0, 0, w, h), 16, 9)
        for ((x, y) in listOf(0.0 to 0.0, 1.0 to 1.0, 0.5 to 0.5, 0.99 to 0.01)) {
            val r = ZoomMath.meteringRect(vis, x, y, 0.06, w, h)
            assertTrue(r[0] >= 0 && r[1] >= 0 && r[2] < w && r[3] < h)
            assertTrue(r[2] > r[0] && r[3] > r[1])
        }
        val c = ZoomMath.meteringRect(vis, 0.5, 0.5, 0.06, w, h)
        assertEquals(w / 2.0, (c[0] + c[2]) / 2.0, 2.0)
        assertEquals(h / 2.0, (c[1] + c[3]) / 2.0, 2.0)
    }

    // Gains the V30 used for its presets (step 1, run 1).
    private val v30 = listOf(
        WbMath.Point(2850, 1.885531, 4.432234),
        WbMath.Point(5500, 2.553113, 2.527472),
        WbMath.Point(6500, 2.859890, 2.015568),
    )

    @Test
    fun gainsAtCalibrationPointsAreExact() {
        for (p in v30) {
            val g = WbMath.gains(p.kelvin, v30)
            assertEquals(p.r, g[0], 1e-9)
            assertEquals(p.b, g[1], 1e-9)
        }
    }

    @Test
    fun warmerTemperatureMeansMoreBlueGain() {
        var lastB = Double.MAX_VALUE
        var lastR = 0.0
        for (k in listOf(2500, 3000, 4000, 5000, 6000, 8000, 10000)) {
            val g = WbMath.gains(k, v30)
            assertTrue("blue gain should fall as kelvin rises", g[1] < lastB)
            assertTrue("red gain should rise as kelvin rises", g[0] > lastR)
            lastB = g[1]
            lastR = g[0]
        }
    }

    @Test
    fun extrapolationIsCloseToHuaweiOwnScale() {
        // The phone's own Kelvin control gave r=1.976 b=4.080 at 3000 K and r=2.994 b=1.842 at 8000 K.
        val g3000 = WbMath.gains(3000, v30)
        assertEquals(1.976, g3000[0], 0.1)
        assertEquals(4.080, g3000[1], 0.3)
        val g8000 = WbMath.gains(8000, v30)
        assertEquals(2.994, g8000[0], 0.4)
        assertEquals(1.842, g8000[1], 0.3)
    }

    @Test
    fun nearestPoint() {
        assertEquals(0, WbMath.nearest(2600, v30))
        assertEquals(1, WbMath.nearest(5300, v30))
        assertEquals(2, WbMath.nearest(9000, v30))
    }

    /** Where EXIF orientation [o] shows stored point ([x], [y]) (unit square, y down). */
    private fun exifShow(o: Int, x: Double, y: Double): Pair<Double, Double> = when (o) {
        1 -> x to y
        2 -> 1 - x to y
        3 -> 1 - x to 1 - y
        4 -> x to 1 - y
        5 -> y to x
        6 -> 1 - y to x
        7 -> 1 - y to 1 - x
        8 -> y to 1 - x
        else -> error("orientation $o")
    }

    @Test
    fun mirroredExifShowsThePhotoMirroredLeftRight() {
        for (o in 1..8) {
            val m = Orientation.mirroredExif(o)
            for ((x, y) in listOf(0.125 to 0.25, 0.75 to 0.5, 0.0 to 1.0)) {  // exact in binary
                val shown = exifShow(o, x, y)
                assertEquals("orientation $o", 1 - shown.first to shown.second, exifShow(m, x, y))
            }
            assertEquals(o, Orientation.mirroredExif(m))
        }
        assertEquals(2, Orientation.mirroredExif(0))
    }

    @Test
    fun flippedExifShowsThePhotoMirroredTopBottom() {
        for (o in 1..8) {
            val f = Orientation.flippedExif(o)
            for ((x, y) in listOf(0.125 to 0.25, 0.75 to 0.5, 0.0 to 1.0)) {
                val shown = exifShow(o, x, y)
                assertEquals("orientation $o", shown.first to 1 - shown.second, exifShow(f, x, y))
            }
            assertEquals(o, Orientation.flippedExif(f))
        }
        assertEquals(4, Orientation.flippedExif(0))
    }

    @Test
    fun orientation() {
        assertEquals(90, Orientation.forBackCamera(90, 0))
        assertEquals(180, Orientation.forBackCamera(90, 90))
        assertEquals(0, Orientation.forBackCamera(90, 270))
        assertEquals(90, Orientation.forBackCamera(90, 350))
        assertEquals(180, Orientation.forBackCamera(90, 100))
    }
}
