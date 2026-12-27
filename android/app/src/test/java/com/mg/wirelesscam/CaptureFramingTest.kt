package com.mg.wirelesscam

import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.media.CaptureFraming
import com.mg.wirelesscam.core.FrameRatio
import com.mg.wirelesscam.media.TexMatrix
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class CaptureFramingTest {
    @Test fun protocolPreservesLegacySourceAndExplicitOverride() {
        val original = CamSettings(rotation = 270, beautyEnabled = false)
        assertEquals("auto", original.frameMode)
        assertFalse(original.glRecording)
        val next = original.merge(JSONObject("""{"frameMode":"landscape","frameFit":"fit"}"""))
        assertEquals(-1, next.rotation)
        assertTrue(next.glRecording)
        assertNotEquals(original.pipelineKey(), next.pipelineKey())
        assertEquals(next, CamSettings().merge(next.toJson()))
        val changed = next.merge(JSONObject("""{"frameMode":"portrait","rotation":180}"""))
        assertEquals(180, changed.rotation)
        assertEquals(next.pipelineKey(), changed.pipelineKey())
        assertEquals("fit", changed.frameFit)
    }

    @Test fun preciseAspectsAndSharedPipelines() {
        val raw = CamSettings(frameMode = "landscape", videoWidth = 1920, videoHeight = 1080)
        val square = raw.copy(frameRatio = "1:1")
        assertEquals(1080 to 1080, square.videoOutput)
        assertEquals(1440 to 1080, raw.copy(frameRatio = "3:4").videoOutput)
        assertNotEquals(square.pipelineKey(), raw.pipelineKey())
        assertEquals(raw.copy(frameRatio = "3:4").pipelineKey(), raw.copy(frameRatio = "4:3").pipelineKey())
        for ((w,h) in listOf(3840 to 2160, 1920 to 1080, 1280 to 720, 960 to 720, 640 to 480)) {
            for (ratio in FrameRatio.choices) {
                val (v,u) = FrameRatio.coded(ratio, w, h)
                assertTrue(v % 2 == 0 && u % 2 == 0 && v <= w && u <= h)
                val (a,b) = ratio.split(":").map(String::toInt)
                val plan = CaptureFraming(270, ratio = ratio)
                assertEquals(a < b, plan.output == 90)
                assertEquals(maxOf(a,b)*u, minOf(a,b)*v)
                val fit = plan.copy(fit = "fit").projection(w,h,v,u)
                val crop = plan.projection(w,h,v,u)
                assertTrue(fit.sx <= 1 && fit.sy <= 1 && crop.sx >= 1 && crop.sy >= 1)
                assertEquals(fit.sx / fit.sy, crop.sx / crop.sy, 1e-7)
            }
        }
    }

    @Test fun proportionalCropOrBars() {
        val upright = CaptureFraming(90, "landscape")
        assertEquals(0, upright.output)
        val crop = upright.projection(1920,1080)
        assertEquals(1.0, crop.sx, 1e-8)
        assertEquals(256.0 / 81, crop.sy, 1e-8)
        assertFalse(crop.bars)
        assertEquals((1.0 - 81.0/256)/2.0, crop.sensor(.5,.0)!!.first, 1e-8)
        val fit = upright.copy(fit = "fit").projection(1920,1080,640,360)
        assertEquals(81.0 / 256, fit.sx, 1e-8)
        assertEquals(1.0, fit.sy, 1e-8)
        assertTrue(fit.bars)
        assertNull(fit.sensor(.2,.5))
        assertNull(fit.sensor(.8,.5))
        val portrait = CaptureFraming(0,"portrait","fit")
        assertEquals(90, portrait.output)
        assertEquals(270, portrait.turn)
        assertEquals(9.0 / 16, portrait.projection(4000,3000).sx, 1e-8)
        assertEquals(0, CaptureFraming(90).turn)
        assertEquals(180, CaptureFraming(270,"portrait").turn)
    }

    @Test fun glAndTapAreInverseInEveryOrientation() {
        for (source in 0..270 step 90) for (mode in listOf("auto","portrait","landscape"))
        for (fit in listOf("fill","fit")) for (flip in listOf("none","horizontal","vertical")) {
            val plan = CaptureFraming(source, mode, fit, flip)
            for ((w,h) in listOf(1920 to 1080, 640 to 360, 720 to 544)) {
                val p = plan.projection(1920,1080,w,h)
                for (x in listOf(.39,.5,.6)) for (y in listOf(.38,.5,.62)) {
                    val vx = (x-.5)*2
                    val vy = (.5-y)*2
                    val a = (p.xx*vx+p.xy*vy) * if (p.flipAxis == TexMatrix.FLIP_S) -1 else 1
                    val b = (p.yx*vx+p.yy*vy) * if (p.flipAxis == TexMatrix.FLIP_T) -1 else 1
                    val sensor = checkNotNull(p.sensor((1+a)/2,(1-b)/2))
                    assertEquals(x,sensor.first,1e-6)
                    assertEquals(y,sensor.second,1e-6)
                }
            }
        }
    }
}
