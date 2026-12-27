package com.mg.wirelesscam

import com.mg.wirelesscam.media.FrameCadence
import com.mg.wirelesscam.media.previewFpsLimit
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class FrameCadenceTest {
    @Test
    fun doNotResampleAnAlreadyThirtyFpsSensor() {
        val cadence = FrameCadence(previewFpsLimit(30))
        for (i in 0 until 1800) assertTrue(cadence.accept(i * 33_080_000L))
        assertEquals(0, previewFpsLimit(24))
        assertEquals(30, previewFpsLimit(null))
        assertEquals(30, previewFpsLimit(60))
        assertEquals(30, previewFpsLimit(120))
    }

    @Test
    fun jitterDoesNotHalveThirtyFps() {
        val cadence = FrameCadence(30)
        val kept = (0 until 300).count {
            cadence.accept(1_000_000_000L + it * 1_000_000_000L / 30 + (if (it % 2 == 0) 0L else -4_000_000L))
        }
        assertEquals(300, kept)
    }

    @Test
    fun fractionalRatiosFollowTheTargetClock() {
        for (fps in listOf(24, 30, 50, 60, 120)) {
            val preview = FrameCadence(30)
            val record = FrameCadence(0)
            var count = 0
            for (i in 0 until fps * 10) {
                val ts = i * 1_000_000_000L / fps
                assertTrue(record.accept(ts))
                if (preview.accept(ts)) count++
            }
            assertEquals(minOf(30, fps) * 10, count)
        }
    }

    @Test
    fun noDuplicateOrBurstAfterPause() {
        val preview = FrameCadence(30)
        assertTrue(preview.accept(0))
        assertFalse(preview.accept(0))
        assertTrue(preview.accept(10_000_000_000L))
        assertFalse(preview.accept(10_001_000_000L))
        assertTrue(preview.accept(10))
    }
}
