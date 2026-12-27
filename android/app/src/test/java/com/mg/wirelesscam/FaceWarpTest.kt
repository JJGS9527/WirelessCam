package com.mg.wirelesscam

import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.media.FaceGrid
import com.mg.wirelesscam.media.FacePoint
import com.mg.wirelesscam.media.FacePose
import com.mg.wirelesscam.media.FaceSmoother
import com.mg.wirelesscam.media.FaceWarp
import com.mg.wirelesscam.media.faceStrength
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test
import kotlin.math.abs

class FaceWarpTest {
    private val head = FacePose(
        FacePoint(166f, 92f), FacePoint(218f, 92f), 20f, 20f,
        FacePoint(152f, 136f), FacePoint(232f, 136f), FacePoint(192f, 113f), 24f,
        FacePoint(192f, 174f), 28f, FacePoint(192f, 108f), 100f, 132f,
    )
    private val base = CamSettings(beautyEnabled = true)
    private val all = base.copy(beautySlim = 100, beautyEyes = 100, beautyNose = 100, beautyChin = 100)

    private fun delta(settings: CamSettings, point: FacePoint, pose: FacePose = head, amount: Float = 1f): FacePoint {
        val sample = FloatArray(2)
        FaceWarp(pose, settings, amount).sample(point.x, point.y, sample)
        return FacePoint(sample[0] - point.x, sample[1] - point.y)
    }

    @Test fun zeroAndBypass() {
        assertFalse(base.shapeActive)
        assertTrue(all.shapeActive)
        assertFalse(all.copy(beautyEnabled = false).shapeActive)
        assertFalse(all.copy(fps = 120).shapeActive)
        assertFalse(all.copy(mode = "photo").shapeActive)
        for (point in listOf(head.leftJaw, head.nose, head.chin, FacePoint(173f, 93f))) {
            assertEquals(0f, delta(base, point).length(), 0f)
            assertEquals(0f, delta(all, point, amount = 0f).length(), 0f)
        }
        assertEquals(0f, delta(all, FacePoint(31f, 29f)).length(), 0f)
    }

    @Test fun inverseMappingTracksLocalAxesAndStrengths() {
        val left = delta(base.copy(beautySlim = 100), head.leftJaw)
        val right = delta(base.copy(beautySlim = 50), head.rightJaw)
        assertEquals(-4.9f, left.x, .001f)
        assertEquals(-left.x / 2f, right.x, .001f)
        val eye = FacePoint(172f, 92f)
        val side = FacePoint(200f, 113f)
        assertTrue(delta(base.copy(beautyEyes = 80), eye).x < -1f)
        assertTrue(delta(base.copy(beautyNose = 80), side).x > 1f)
        assertEquals(0f, delta(base.copy(beautyNose = 100), head.chin).length(), 0f)
        val shorter = delta(base.copy(beautyChin = -85), head.chin)
        val longer = delta(base.copy(beautyChin = 85), head.chin)
        assertTrue(shorter.y > 0 && longer.y < 0)
        assertEquals(-longer.y, shorter.y, .001f)
        val turned = head.copy(leftEye = FacePoint(220f, 70f), rightEye = FacePoint(220f, 122f),
            chin = FacePoint(144f, 96f))
        val v = delta(base.copy(beautyChin = 85), turned.chin, turned)
        assertEquals(-longer.y, v.x, .001f)
        assertEquals(0f, v.y, .001f)
    }

    @Test fun validSamplingAndNoFoldoverAtFullIntensity() {
        for (chin in listOf(-100, 100)) {
            val grid = FaceGrid()
            grid.update(head, all.copy(beautyChin = chin), 1f, 384f, 216f)
            val v = grid.vertices
            for (i in 0 until v.capacity() step 4) {
                assertTrue(v[i + 2] in 0f..1f && v[i + 3] in -.00001f..1.00001f)
                if (abs(v[i]) >= .9999f || abs(v[i + 1]) >= .9999f) {
                    assertEquals((v[i] + 1f) / 2f, v[i + 2], .00001f)
                    assertEquals((v[i + 1] + 1f) / 2f, v[i + 3], .00001f)
                }
            }
            for (i in 0 until grid.indices.capacity() step 3) {
                val a = grid.indices[i].toInt() * 4
                val b = grid.indices[i + 1].toInt() * 4
                val c = grid.indices[i + 2].toInt() * 4
                fun cross(offset: Int): Float = (v[b + offset] - v[a + offset]) * (v[c + offset + 1] - v[a + offset + 1]) -
                    (v[c + offset] - v[a + offset]) * (v[b + offset + 1] - v[a + offset + 1])
                if (abs(cross(0)) > 1e-8f) assertTrue(cross(0) * cross(2) > 0f)
            }
        }
    }

    @Test fun staleFramesFadeAndAPoseJumpDoesNotBlendTwoFaces() {
        assertEquals(0f, faceStrength(-1L), 0f)
        assertEquals(1f, faceStrength(70_000_000L), 0f)
        assertTrue(faceStrength(210_000_000L) in .1f.. .9f)
        assertEquals(0f, faceStrength(300_000_000L), 0f)
        val smoother = FaceSmoother()
        smoother.accept(head, 1)
        val motion = smoother.accept(head.copy(nose = FacePoint(193f, 114f)), 56_000_000)
        assertTrue(motion.nose.x > 192f && motion.nose.x < 193f)
        val jump = head.copy(nose = FacePoint(268f, 146f))
        assertEquals(jump, smoother.accept(jump, 101_000_000))
        smoother.reset()
        assertEquals(motion, smoother.accept(motion, 111_000_000))
        assertNull(FacePose.fromMesh(FloatArray(936), 384, 216))
    }
}
