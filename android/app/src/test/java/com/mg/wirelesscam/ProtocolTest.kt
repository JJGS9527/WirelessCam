package com.mg.wirelesscam

import com.mg.wirelesscam.core.Bitrates
import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.core.Capabilities
import com.mg.wirelesscam.core.VideoOption
import com.mg.wirelesscam.core.normalizePin
import com.mg.wirelesscam.core.fallbackAvcOptions
import com.mg.wirelesscam.media.MediaNames
import com.mg.wirelesscam.net.Frames
import org.json.JSONObject
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotEquals
import org.junit.Assert.assertTrue
import org.junit.Test
import java.io.ByteArrayInputStream
import java.io.DataInputStream
import java.nio.ByteBuffer

class ProtocolTest {
    @Test
    fun noHardwareOnlyOffersUsableAvcModes() {
        val candidates = setOf(1920 to 1080, 1280 to 720, 640 to 480)
        val formats = fallbackAvcOptions(candidates, setOf(15, 24, 30, 60)) { w, _, fps -> w == 640 || fps == 30 }
        assertEquals(listOf(
            VideoOption(1280, 720, "h264", listOf(30)),
            VideoOption(640, 480, "h264", listOf(15, 24, 30)),
        ), formats)
        assertTrue(fallbackAvcOptions(candidates, setOf(30)) { _, _, _ -> false }.isEmpty())
        assertTrue(fallbackAvcOptions(setOf(1920 to 1080), setOf(30)) { _, _, _ -> true }.isEmpty())
    }

    @Test
    fun pairingCodePreservesLeadingZeroesAcrossLocales() {
        assertEquals("001234", normalizePin("001234"))
        assertEquals("001234", normalizePin("٠٠١٢٣٤"))
        assertEquals("123456", normalizePin("１２３４５６"))
        assertEquals(null, normalizePin(null))
        assertEquals(null, normalizePin("12345"))
        assertEquals(null, normalizePin("12345A"))
    }

    @Test
    fun jsonFrameRoundTrip() {
        val bytes = Frames.json(JSONObject().put("type", "ping").put("id", 7).put("中文", "可以"))
        assertEquals(bytes.size - 4, ByteBuffer.wrap(bytes).int)
        val f = Frames.read(DataInputStream(ByteArrayInputStream(bytes)))
        assertEquals(Frames.JSON, f.type)
        val j = Frames.parseJson(f)!!
        assertEquals("ping", j.getString("type"))
        assertEquals(7, j.getInt("id"))
        assertEquals("可以", j.getString("中文"))
    }

    @Test
    fun videoFrameLayout() {
        val data = byteArrayOf(0, 0, 0, 1, 0x65, 1, 2, 3)
        val bytes = Frames.video(123_456_789L, true, data)
        val bb = ByteBuffer.wrap(bytes)
        assertEquals(1 + 1 + 8 + data.size, bb.int)
        assertEquals(Frames.VIDEO, bb.get().toInt())
        assertEquals(Frames.FLAG_KEYFRAME, bb.get().toInt())
        assertEquals(123_456_789L, bb.long)
        val rest = ByteArray(bb.remaining())
        bb.get(rest)
        assertArrayEquals(data, rest)
    }

    @Test
    fun twoFramesBackToBack() {
        val a = Frames.json(JSONObject().put("type", "a"))
        val b = Frames.video(1, false, byteArrayOf(9, 9))
        val input = DataInputStream(ByteArrayInputStream(a + b))
        assertEquals("a", Frames.parseJson(Frames.read(input))!!.getString("type"))
        val v = Frames.read(input)
        assertEquals(Frames.VIDEO, v.type)
        assertEquals(1 + 8 + 2, v.payload.size)
    }

    @Test
    fun settingsMergeOnlyChangesGivenKeys() {
        val s = CamSettings()
        val m = s.merge(JSONObject().put("zoom", 2.5).put("wbMode", "daylight"))
        assertEquals(2.5, m.zoom, 0.0)
        assertEquals("daylight", m.wbMode)
        assertEquals(s.copy(zoom = 2.5, wbMode = "daylight"), m)
        // Round trip through JSON.
        assertEquals(m, CamSettings().merge(m.toJson()))
    }

    @Test
    fun pipelineKeyIgnoresRequestLevelSettings() {
        val s = CamSettings()
        assertEquals(s.pipelineKey(), s.copy(zoom = 3.0, iso = 800, wbMode = "cloudy", torch = true).pipelineKey())
        assertNotEquals(s.pipelineKey(), s.copy(fps = 60).pipelineKey())
        assertNotEquals(s.pipelineKey(), s.copy(mode = CamSettings.MODE_PHOTO).pipelineKey())
        // A flipped recording goes through GL: a different pipeline in video mode, not in photo mode.
        val h = s.copy(flip = CamSettings.FLIP_HORIZONTAL)
        assertNotEquals(s.pipelineKey(), h.pipelineKey())
        assertEquals(h.pipelineKey(), s.copy(flip = CamSettings.FLIP_VERTICAL).pipelineKey())
        val photo = s.copy(mode = CamSettings.MODE_PHOTO)
        assertEquals(photo.pipelineKey(), photo.copy(flip = CamSettings.FLIP_HORIZONTAL).pipelineKey())
    }

    @Test
    fun videoBeautyIsOptInAndLevelsRoundTripWithoutEncoderRestart() {
        assertTrue(caps.toJson().getBoolean("canBeauty"))
        val off = CamSettings()
        assertTrue(caps.toJson().getBoolean("canFaceShape"))
        val raw = off.merge(JSONObject().put("beautySlim", 106).put("beautyEyes", -17)
            .put("beautyNose", 42).put("beautyChin", -140))
        val shape = caps.sanitize(raw)
        assertFalse(shape.shapeActive)
        assertEquals(100, shape.beautySlim)
        assertEquals(0, shape.beautyEyes)
        assertEquals(42, shape.beautyNose)
        assertEquals(-100, shape.beautyChin)
        assertEquals(100, caps.sanitize(shape.copy(beautyChin = 150)).beautyChin)
        assertEquals(shape, off.merge(shape.toJson()))
        val active = shape.copy(beautyEnabled = true)
        assertTrue(active.shapeActive)
        assertFalse(active.copy(fps = 120).shapeActive)
        assertFalse(active.copy(mode = "photo").shapeActive)
        assertEquals(off.copy(beautyEnabled = true).pipelineKey(), active.pipelineKey())
        assertTrue(off.copy(beautyEnabled = true, beautyChin = -1).shapeActive)
        assertFalse(off.copy(beautyEnabled = true).shapeActive)
        assertFalse(off.beautyEnabled)
        assertFalse(off.glRecording)
        val on = off.merge(JSONObject().put("beautyEnabled", true))
        assertNotEquals(off.pipelineKey(), on.pipelineKey())
        assertTrue(on.glRecording)
        val tuned = caps.sanitize(on.merge(JSONObject().put("beautySmooth", 133)
            .put("beautyBright", 41).put("beautyRosy", -20)))
        assertEquals(100, tuned.beautySmooth)
        assertEquals(41, tuned.beautyBright)
        assertEquals(0, tuned.beautyRosy)
        assertEquals(tuned, CamSettings().merge(tuned.toJson()))
        assertEquals(on.pipelineKey(), tuned.pipelineKey())
        assertEquals(on.pipelineKey(), on.copy(beautySmooth = 0, beautyBright = 0, beautyRosy = 0).pipelineKey())
        assertEquals(41, tuned.merge(JSONObject().put("beautyEnabled", false)).beautyBright)
        assertTrue(tuned.copy(flip = "horizontal").glRecording)
        assertFalse(tuned.copy(fps = 120).glRecording)
        assertFalse(tuned.copy(mode = "photo").beautyActive)
        assertTrue(tuned.copy(fps = 60).beautyActive)
    }

    @Test
    fun flipSurvivesJsonAndUnknownValuesAreIgnored() {
        val s = CamSettings().merge(JSONObject().put("flip", "vertical"))
        assertEquals(CamSettings.FLIP_VERTICAL, s.flip)
        assertEquals(s, CamSettings().merge(s.toJson()))
        assertEquals(CamSettings.FLIP_NONE, caps.sanitize(CamSettings(flip = "sideways")).flip)
        assertEquals(CamSettings.FLIP_HORIZONTAL, caps.sanitize(CamSettings(flip = "horizontal")).flip)
        assertTrue(caps.toJson().getBoolean("canFlip"))
    }

    private val caps = Capabilities(
        videoOptions = listOf(
            VideoOption(1920, 1080, "h264", listOf(24, 25, 30, 60, 120)),
            VideoOption(3840, 2160, "h264", listOf(24, 25, 30)),
            VideoOption(3840, 2160, "hevc", listOf(24, 25, 30, 60)),
        ),
        photoSizes = listOf(intArrayOf(7296, 5472), intArrayOf(3648, 2736), intArrayOf(3840, 2160)),
        isoMin = 50, isoMax = 6400,
        shutterMinNs = 125_000, shutterMaxNs = 1_000_000_000,
        evMin = -4, evMax = 4, evStep = 0.5,
        minFocusDiopters = 10.0,
        maxZoom = 10.0, wideZoom = 0.6, teleZoom = 3.0,
        hasFlash = true,
        wbPresets = listOf("incandescent", "fluorescent", "daylight", "cloudy"),
        kelvinMin = 2500, kelvinMax = 10000,
        hasStabilization = true,
    )

    @Test
    fun sanitizeFraming() {
        val clean = caps.sanitize(CamSettings(frameMode = "sideways", frameFit = "stretch"))
        assertEquals("auto", clean.frameMode)
        assertEquals("fill", clean.frameFit)
        val valid = caps.sanitize(clean.copy(frameMode = "portrait", frameFit = "fit"))
        assertEquals("portrait", valid.frameMode)
        assertEquals("fit", valid.frameFit)
        assertTrue(caps.toJson().getBoolean("canFrameMode"))
        val precise = caps.sanitize(clean.merge(JSONObject("""{"zoom":1.013,"frameRatio":"3:4"}""")))
        assertEquals(1.01, precise.zoom, 1e-8)
        assertEquals("portrait", precise.frameMode)
        assertEquals("3:4", precise.frameRatio)
        assertEquals("native", caps.sanitize(precise.merge(JSONObject("""{"frameMode":"auto"}"""))).frameRatio)
        assertEquals(5, caps.toJson().getJSONArray("frameRatios").length())
    }

    @Test
    fun sanitizeClampsToCapabilities() {
        val s = caps.sanitize(
            CamSettings(zoom = 50.0, iso = 1_000_000, evIndex = 9, focusDistance = 99.0, wbKelvin = 100, wbMode = "nonsense", rotation = 45),
        )
        assertEquals(10.0, s.zoom, 0.0)
        assertEquals(6400, s.iso)
        assertEquals(4, s.evIndex)
        assertEquals(10.0, s.focusDistance, 0.0)
        assertEquals(2500, s.wbKelvin)
        assertEquals(CamSettings.WB_AUTO, s.wbMode)
        assertEquals(CamSettings.ROTATION_AUTO, s.rotation)
        assertEquals(0.6, caps.sanitize(CamSettings(zoom = 0.1)).zoom, 0.0)
    }

    @Test
    fun sanitizePicksASupportedVideoCombination() {
        // 4K H.264 has no 60 fps here: fall back to the highest rate at or below the request.
        val a = caps.sanitize(CamSettings(videoWidth = 3840, videoHeight = 2160, codec = "h264", fps = 60))
        assertEquals(30, a.fps)
        // 4K H.265 does 60.
        assertEquals(60, caps.sanitize(CamSettings(videoWidth = 3840, videoHeight = 2160, codec = "hevc", fps = 60)).fps)
        // Unknown size: 1080p.
        val b = caps.sanitize(CamSettings(videoWidth = 1000, videoHeight = 1000))
        assertEquals(1920, b.videoWidth)
        assertTrue(caps.sanitize(CamSettings(fps = 120)).isHighSpeed)
        assertFalse(caps.sanitize(CamSettings(fps = 120, mode = CamSettings.MODE_PHOTO)).isHighSpeed)
    }

    @Test
    fun automaticBitrates() {
        assertEquals(16_000_000, Bitrates.auto(1920, 1080, 30, "h264"))
        assertEquals(24_000_000, Bitrates.auto(1920, 1080, 60, "h264"))
        assertEquals(40_000_000, Bitrates.auto(1920, 1080, 120, "h264"))
        assertEquals(50_000_000, Bitrates.auto(3840, 2160, 30, "h264"))
        assertEquals(35_000_000, Bitrates.auto(3840, 2160, 30, "hevc"))
    }

    @Test
    fun fileNamesAreSafe() {
        assertTrue(MediaNames.isSafeName("VID_20261225_153012.mp4"))
        assertTrue(MediaNames.isSafeName("IMG_20261225_153012_123.jpg"))
        assertFalse(MediaNames.isSafeName("../secret"))
        assertFalse(MediaNames.isSafeName("a/b.mp4"))
        assertFalse(MediaNames.isSafeName(".hidden"))
        assertFalse(MediaNames.isSafeName(""))
        assertEquals("VID_1.json", MediaNames.sidecarOf("VID_1.mp4"))
    }
}
