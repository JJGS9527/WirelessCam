package com.mg.wirelesscam

import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.core.FrameRatio
import com.mg.wirelesscam.media.CameraStream
import com.mg.wirelesscam.media.CaptureFraming
import com.mg.wirelesscam.media.VideoGeometry
import org.json.JSONObject
import org.junit.Assert.*
import org.junit.Test

class VideoGeometryTest {
    private val streams = listOf(
        CameraStream(1440, 1080, 60), CameraStream(2048, 1536, 30),
        CameraStream(3008, 2256, 30), CameraStream(3648, 2736, 30),
    )
    private val landscape = CamSettings(videoWidth = 3840, videoHeight = 2160,
        frameMode = "landscape", frameRatio = "16:9")

    @Test fun avoidUpscaleAndNegotiateAlignment() {
        val plan = CaptureFraming(90, "landscape", ratio = "16:9")
        assertEquals(VideoGeometry(3648,2736,2720,1530), VideoGeometry.choose(landscape,plan,streams))
        val g = VideoGeometry.choose(landscape,plan,streams) { _, h -> h % 8 == 0 }
        assertEquals(VideoGeometry(3648,2736,2688,1512), g)
        val meta = g.describe(JSONObject(), plan)
        assertEquals(2736,meta.getInt("sampleWidth"))
        assertEquals(1539,meta.getInt("sampleHeight"))
        assertEquals(1512,meta.getInt("recordHeight"))
        assertEquals(2688,meta.getInt("imageWidth"))
        val turned = plan.copy(source=0, mode="portrait", ratio="9:16")
        assertEquals(1512,g.describe(JSONObject(),turned).getInt("recordWidth"))
        assertEquals(VideoGeometry(3840,2160,2144,1206),VideoGeometry.choose(landscape, plan,emptyList()))
        assertEquals(VideoGeometry(3840,2160,3840,2160),VideoGeometry.choose(landscape,plan.copy(source=180),streams))
    }

    @Test fun noUnsupportedRatesOrHighSpeedInputs() {
        val plan = CaptureFraming(270, "landscape", ratio = "16:9")
        val hd = landscape.copy(videoWidth=1920,videoHeight=1080)
        assertEquals(VideoGeometry(3008,2256,1920,1080),VideoGeometry.choose(hd,plan,streams))
        assertEquals(VideoGeometry(1440,1080,1056,594),VideoGeometry.choose(hd.copy(fps=60),plan,streams))
        assertEquals(VideoGeometry(1920,1080,1056,594), VideoGeometry.choose(hd.copy(fps=120),plan,
            listOf(CameraStream(3008,2256,120))))
    }

    @Test fun dimensionsMatchEveryPoseAndAspect() {
        for (r in FrameRatio.choices + "native") for (pose in listOf(0,90,180,270))
            for (fit in listOf("fill","fit")) for (w in listOf(1280,1920,3840)) for (fps in listOf(24,30,60)) {
                val s = landscape.copy(videoWidth = w, videoHeight = w*9/16, fps = fps,
                    frameMode = FrameRatio.mode(r), frameRatio = r, frameFit = fit)
                val p = CaptureFraming(pose, s.frameMode, fit, ratio = r)
                val g = VideoGeometry.choose(s,p,streams)
                val (a,b) = FrameRatio.units(r,s.videoWidth,s.videoHeight)
                assertEquals(a*g.height,b*g.width)
                assertTrue(g.width % 2 == 0 && g.height % 2 == 0)
                assertTrue(g.width <= s.videoWidth && g.height <= s.videoHeight)
                assertTrue(g.scale(p) <= 1.0)
                val m = g.describe(JSONObject(),p)
                for (axis in listOf("Width","Height")) {
                    val sample = m.getInt("sample"+axis)
                    val image = m.getInt("image"+axis)
                    val result = m.getInt("record"+axis)
                    assertTrue(image in 1..sample && image <= result)
                    if (fit == "fill") assertEquals(result, image)
                }
            }
    }
}
