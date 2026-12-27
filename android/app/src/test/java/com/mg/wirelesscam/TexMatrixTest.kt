package com.mg.wirelesscam

import com.mg.wirelesscam.media.TexMatrix
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * SurfaceTexture's matrix is built like GLConsumer::computeTransformMatrix in Android:
 * FlipV * Crop * (FlipH?) * (FlipV?) * (Rot90?), column-major.
 */
class TexMatrixTest {
    private fun mul(a: FloatArray, b: FloatArray): FloatArray {
        val r = FloatArray(16)
        for (c in 0 until 4) for (row in 0 until 4) {
            var s = 0f
            for (k in 0 until 4) s += a[k * 4 + row] * b[c * 4 + k]
            r[c * 4 + row] = s
        }
        return r
    }

    private val identity = floatArrayOf(1f, 0f, 0f, 0f, 0f, 1f, 0f, 0f, 0f, 0f, 1f, 0f, 0f, 0f, 0f, 1f)
    private val flipH = floatArrayOf(-1f, 0f, 0f, 0f, 0f, 1f, 0f, 0f, 0f, 0f, 1f, 0f, 1f, 0f, 0f, 1f)
    private val flipV = floatArrayOf(1f, 0f, 0f, 0f, 0f, -1f, 0f, 0f, 0f, 0f, 1f, 0f, 0f, 1f, 0f, 1f)
    private val rot90 = floatArrayOf(0f, 1f, 0f, 0f, -1f, 0f, 0f, 0f, 0f, 0f, 1f, 0f, 1f, 0f, 0f, 1f)

    private fun crop(sx: Float, sy: Float, tx: Float, ty: Float) =
        floatArrayOf(sx, 0f, 0f, 0f, 0f, sy, 0f, 0f, 0f, 0f, 1f, 0f, tx, ty, 0f, 1f)

    /** The matrix SurfaceTexture reports for a buffer with [transform] and [cropM]. */
    private fun surfaceTexture(transform: FloatArray, cropM: FloatArray = identity) = mul(flipV, mul(cropM, transform))

    private fun assertMatrix(expected: FloatArray, actual: FloatArray) = assertArrayEquals(expected, actual, 1e-5f)

    @Test
    fun plainBufferIsLeftAlone() {
        val m = surfaceTexture(identity)
        assertMatrix(m, TexMatrix.withoutOrientation(m))
        assertFalse(TexMatrix.swapsAxes(m))
    }

    @Test
    fun backCameraRotationIsRemoved() {
        // Back camera, sensor orientation 90: the camera tags its buffers with ROT_90.
        val m = surfaceTexture(rot90)
        assertTrue(TexMatrix.swapsAxes(m))
        assertMatrix(flipV, TexMatrix.withoutOrientation(m))
        // The bottom-left corner of the output shows the bottom-left of the buffer (t = 1 in GL).
        assertArrayEquals(floatArrayOf(0f, 1f), TexMatrix.apply(TexMatrix.withoutOrientation(m), 0f, 0f), 1e-5f)
    }

    @Test
    fun everyTurnAndFlipIsRemovedButTheCropStays() {
        val c = crop(0.9f, 0.8f, 0.05f, 0.1f)
        val expected = mul(flipV, c)
        val transforms = listOf(
            identity, flipH, flipV, mul(flipH, flipV),                 // 0, mirror, flip, 180
            rot90, mul(flipH, rot90), mul(flipV, rot90), mul(mul(flipH, flipV), rot90), // 90, ..., 270
        )
        for (t in transforms) assertMatrix(expected, TexMatrix.withoutOrientation(surfaceTexture(t, c)))
    }

    @Test
    fun flipMirrorsTheDrawnPicture() {
        val m = mul(flipV, crop(0.9f, 0.8f, 0.05f, 0.1f))
        // Left-right: the output's left edge (s = 0) shows what the right edge (s = 1) showed.
        val s = TexMatrix.flipped(m, TexMatrix.FLIP_S)
        assertArrayEquals(TexMatrix.apply(m, 1f, 0.3f), TexMatrix.apply(s, 0f, 0.3f), 1e-5f)
        assertArrayEquals(TexMatrix.apply(m, 0.2f, 0.3f), TexMatrix.apply(s, 0.8f, 0.3f), 1e-5f)
        // Top-bottom.
        val t = TexMatrix.flipped(m, TexMatrix.FLIP_T)
        assertArrayEquals(TexMatrix.apply(m, 0.4f, 1f), TexMatrix.apply(t, 0.4f, 0f), 1e-5f)
        assertArrayEquals(TexMatrix.apply(m, 0.4f, 0.25f), TexMatrix.apply(t, 0.4f, 0.75f), 1e-5f)
        // Twice is the original.
        assertMatrix(m, TexMatrix.flipped(s, TexMatrix.FLIP_S))
        assertMatrix(m, TexMatrix.flipped(m, TexMatrix.FLIP_NONE))
    }

    @Test
    fun flipAxisFollowsTheRotation() {
        // Shown upright (0/180) the picture's x axis is left-right; turned (90/270) its y axis is.
        for (r in listOf(0, 180)) {
            assertTrue(TexMatrix.axisFor(horizontal = true, r) == TexMatrix.FLIP_S)
            assertTrue(TexMatrix.axisFor(horizontal = false, r) == TexMatrix.FLIP_T)
        }
        for (r in listOf(90, 270)) {
            assertTrue(TexMatrix.axisFor(horizontal = true, r) == TexMatrix.FLIP_T)
            assertTrue(TexMatrix.axisFor(horizontal = false, r) == TexMatrix.FLIP_S)
        }
    }

    @Test
    fun otherMatricesAreReturnedUnchanged() {
        val skewed = floatArrayOf(0.7f, 0.7f, 0f, 0f, -0.7f, 0.7f, 0f, 0f, 0f, 0f, 1f, 0f, 0.5f, 0f, 0f, 1f)
        assertMatrix(skewed, TexMatrix.withoutOrientation(skewed))
    }
}
