package com.mg.wirelesscam.core

import org.json.JSONArray
import org.json.JSONObject

/**
 * Everything the computer can set. Sent as JSON in both directions; a partial JSON object only
 * changes the keys it contains ([merge]).
 */
data class CamSettings(
    /** "video": 16:9 preview, recording; "photo": 4:3 preview, full-size photos. */
    val mode: String = MODE_VIDEO,
    /** Relative to the main lens: 0.6 = ultra-wide, 1 = main, 3 and above use the telephoto lens. */
    val zoom: Double = 1.0,
    val focusMode: String = FOCUS_CONTINUOUS,
    /** Manual focus in diopters (1 / metres): 0 = infinity, 10 = 10 cm. */
    val focusDistance: Double = 0.0,
    val exposureMode: String = EXPOSURE_AUTO,
    /** Exposure compensation in device steps (0.5 EV on this phone). */
    val evIndex: Int = 0,
    val aeLock: Boolean = false,
    val iso: Int = 400,
    val shutterNs: Long = 16_666_667L,
    val wbMode: String = WB_AUTO,
    val wbKelvin: Int = 5000,
    val awbLock: Boolean = false,
    val torch: Boolean = false,
    val photoFlash: String = FLASH_OFF,
    val videoWidth: Int = 1920,
    val videoHeight: Int = 1080,
    val fps: Int = 30,
    val codec: String = CODEC_H264,
    /** Bits per second; 0 = chosen automatically from resolution, frame rate and codec. */
    val bitrate: Int = 0,
    /** Electronic stabilization. Off by default: the phone is normally on a stand. */
    val stabilization: Boolean = false,
    val photoWidth: Int = 7296,
    val photoHeight: Int = 5472,
    /** Source orientation correction. -1 follows gravity, including in forced framing modes. */
    val rotation: Int = ROTATION_AUTO,
    val frameMode: String = FRAME_AUTO,
    val frameFit: String = FRAME_FILL,
    val frameRatio: String = FrameRatio.NATIVE,
    /** Mirror the picture (preview, videos and photos) as seen after the rotation: none / horizontal / vertical. */
    val flip: String = FLIP_NONE,
    /** Keep the chosen levels when bypassing the effect. */
    val beautyEnabled: Boolean = false,
    val beautySmooth: Int = 38,
    val beautyBright: Int = 20,
    val beautyRosy: Int = 12,
    val beautySlim: Int = 0,
    val beautyEyes: Int = 0,
    val beautyNose: Int = 0,
    /** Negative shortens the chin. Positive lengthens it. */
    val beautyChin: Int = 0,
) {
    val isHighSpeed: Boolean get() = mode == MODE_VIDEO && fps >= 120
    val beautyActive: Boolean get() = beautyEnabled && mode == MODE_VIDEO && !isHighSpeed
    val shapeActive: Boolean get() = beautyActive &&
        (beautySlim != 0 || beautyEyes != 0 || beautyNose != 0 || beautyChin != 0)
    val glRecording: Boolean get() = mode == MODE_VIDEO && (flip != FLIP_NONE || beautyActive || frameMode != FRAME_AUTO)

    val videoOutput get() = FrameRatio.coded(frameRatio, videoWidth, videoHeight)
    val effectiveBitrate: Int get() = if (bitrate > 0) bitrate else Bitrates.auto(videoWidth, videoHeight, fps, codec)

    /** Settings that need a new camera session and new encoders when they change. */
    fun pipelineKey(): String =
        "$mode|${videoWidth}x$videoHeight|$fps|$codec|$bitrate|${photoWidth}x$photoHeight|$glRecording|$beautyActive|${FrameRatio.family(frameRatio)}"

    fun toJson(): JSONObject = JSONObject()
        .put("mode", mode)
        .put("zoom", zoom)
        .put("focusMode", focusMode)
        .put("focusDistance", focusDistance)
        .put("exposureMode", exposureMode)
        .put("evIndex", evIndex)
        .put("aeLock", aeLock)
        .put("iso", iso)
        .put("shutterNs", shutterNs)
        .put("wbMode", wbMode)
        .put("wbKelvin", wbKelvin)
        .put("awbLock", awbLock)
        .put("torch", torch)
        .put("photoFlash", photoFlash)
        .put("videoWidth", videoWidth)
        .put("videoHeight", videoHeight)
        .put("fps", fps)
        .put("codec", codec)
        .put("bitrate", bitrate)
        .put("stabilization", stabilization)
        .put("photoWidth", photoWidth)
        .put("photoHeight", photoHeight)
        .put("rotation", rotation)
        .put("frameMode", frameMode)
        .put("frameFit", frameFit)
        .put("frameRatio", frameRatio)
        .put("flip", flip)
        .put("beautyEnabled", beautyEnabled)
        .put("beautySmooth", beautySmooth)
        .put("beautyBright", beautyBright)
        .put("beautyRosy", beautyRosy)
        .put("beautySlim", beautySlim)
        .put("beautyEyes", beautyEyes)
        .put("beautyNose", beautyNose)
        .put("beautyChin", beautyChin)

    /** Returns a copy with the keys present in [j] applied. Unknown keys are ignored. */
    fun merge(j: JSONObject): CamSettings = copy(
        mode = j.optString("mode", mode),
        zoom = if (j.has("zoom")) j.getDouble("zoom") else zoom,
        focusMode = j.optString("focusMode", focusMode),
        focusDistance = if (j.has("focusDistance")) j.getDouble("focusDistance") else focusDistance,
        exposureMode = j.optString("exposureMode", exposureMode),
        evIndex = if (j.has("evIndex")) j.getInt("evIndex") else evIndex,
        aeLock = if (j.has("aeLock")) j.getBoolean("aeLock") else aeLock,
        iso = if (j.has("iso")) j.getInt("iso") else iso,
        shutterNs = if (j.has("shutterNs")) j.getLong("shutterNs") else shutterNs,
        wbMode = j.optString("wbMode", wbMode),
        wbKelvin = if (j.has("wbKelvin")) j.getInt("wbKelvin") else wbKelvin,
        awbLock = if (j.has("awbLock")) j.getBoolean("awbLock") else awbLock,
        torch = if (j.has("torch")) j.getBoolean("torch") else torch,
        photoFlash = j.optString("photoFlash", photoFlash),
        videoWidth = if (j.has("videoWidth")) j.getInt("videoWidth") else videoWidth,
        videoHeight = if (j.has("videoHeight")) j.getInt("videoHeight") else videoHeight,
        fps = if (j.has("fps")) j.getInt("fps") else fps,
        codec = j.optString("codec", codec),
        bitrate = if (j.has("bitrate")) j.getInt("bitrate") else bitrate,
        stabilization = if (j.has("stabilization")) j.getBoolean("stabilization") else stabilization,
        photoWidth = if (j.has("photoWidth")) j.getInt("photoWidth") else photoWidth,
        photoHeight = if (j.has("photoHeight")) j.getInt("photoHeight") else photoHeight,
        rotation = when {
            j.has("rotation") -> j.getInt("rotation")
            j.has("frameRatio") && j.optString("frameRatio") != frameRatio -> ROTATION_AUTO
            j.has("frameMode") && j.optString("frameMode") != frameMode -> ROTATION_AUTO
            else -> rotation
        },
        frameMode = j.optString("frameMode", if (j.optString("frameRatio") == FrameRatio.NATIVE) FRAME_AUTO else frameMode),
        frameFit = j.optString("frameFit", frameFit),
        frameRatio = j.optString("frameRatio", if (j.has("frameMode")) FrameRatio.NATIVE else frameRatio),
        flip = j.optString("flip", flip),
        beautyEnabled = if (j.has("beautyEnabled")) j.getBoolean("beautyEnabled") else beautyEnabled,
        beautySmooth = if (j.has("beautySmooth")) j.getInt("beautySmooth") else beautySmooth,
        beautyBright = if (j.has("beautyBright")) j.getInt("beautyBright") else beautyBright,
        beautyRosy = if (j.has("beautyRosy")) j.getInt("beautyRosy") else beautyRosy,
        beautySlim = if (j.has("beautySlim")) j.getInt("beautySlim") else beautySlim,
        beautyEyes = if (j.has("beautyEyes")) j.getInt("beautyEyes") else beautyEyes,
        beautyNose = if (j.has("beautyNose")) j.getInt("beautyNose") else beautyNose,
        beautyChin = if (j.has("beautyChin")) j.getInt("beautyChin") else beautyChin,
    )

    companion object {
        const val MODE_VIDEO = "video"
        const val MODE_PHOTO = "photo"
        const val FOCUS_CONTINUOUS = "continuous"
        const val FOCUS_AUTO = "auto"
        const val FOCUS_MANUAL = "manual"
        const val EXPOSURE_AUTO = "auto"
        const val EXPOSURE_MANUAL = "manual"
        const val WB_AUTO = "auto"
        const val WB_MANUAL = "manual"
        const val FLASH_OFF = "off"
        const val FLASH_ON = "on"
        const val FLASH_AUTO = "auto"
        const val CODEC_H264 = "h264"
        const val CODEC_HEVC = "hevc"
        const val ROTATION_AUTO = -1
        const val FRAME_AUTO = "auto"
        const val FRAME_LANDSCAPE = "landscape"
        const val FRAME_PORTRAIT = "portrait"
        const val FRAME_FILL = "fill"
        const val FRAME_FIT = "fit"
        const val FLIP_NONE = "none"
        const val FLIP_HORIZONTAL = "horizontal"
        const val FLIP_VERTICAL = "vertical"
    }
}

object Bitrates {
    /** Default recording bitrate. */
    fun auto(width: Int, height: Int, fps: Int, codec: String): Int {
        val pixels = width.toLong() * height
        val base = when {
            pixels >= 3840L * 2160 -> 50_000_000
            pixels >= 1920L * 1080 -> 16_000_000
            else -> 8_000_000
        }
        val fpsFactor = when {
            fps >= 120 -> 2.5
            fps >= 60 -> 1.5
            else -> 1.0
        }
        val codecFactor = if (codec == CamSettings.CODEC_HEVC) 0.7 else 1.0
        return (base * fpsFactor * codecFactor).toInt()
    }
}

/** One recordable resolution + codec with the frame rates it supports. */
data class VideoOption(val width: Int, val height: Int, val codec: String, val fps: List<Int>)

/** Conservative fallback for devices without any usable hardware recording format.
 * Two encoders (preview and recording) run at once. Require both camera and CPU codec
 * support for the exact setting and keep the software path at or below 720p30.
 */
internal fun fallbackAvcOptions(
    sizes: Set<Pair<Int, Int>>,
    fixedRates: Set<Int>,
    canEncode: (Int, Int, Int) -> Boolean,
): List<VideoOption> =
    listOf(1280 to 720, 640 to 480).filter { it in sizes }.mapNotNull { (w, h) ->
        val fps = listOf(15, 24, 25, 30).filter { it in fixedRates && canEncode(w, h, it) }
        if (fps.isEmpty()) null else VideoOption(w, h, CamSettings.CODEC_H264, fps)
    }

/** What this phone supports; sent to the computer so it can build its controls. */
data class Capabilities(
    val videoOptions: List<VideoOption>,
    val photoSizes: List<IntArray>,
    val isoMin: Int,
    val isoMax: Int,
    val shutterMinNs: Long,
    val shutterMaxNs: Long,
    val evMin: Int,
    val evMax: Int,
    val evStep: Double,
    val minFocusDiopters: Double,
    val maxZoom: Double,
    /** Zoom value of the ultra-wide lens (e.g. 0.6), or null when there is none. */
    val wideZoom: Double?,
    /** Zoom value where the telephoto lens takes over, or null when there is none. */
    val teleZoom: Double?,
    val hasFlash: Boolean,
    val wbPresets: List<String>,
    val kelvinMin: Int,
    val kelvinMax: Int,
    val hasStabilization: Boolean,
) {
    fun toJson(): JSONObject {
        val vo = JSONArray()
        for (o in videoOptions) {
            vo.put(JSONObject().put("width", o.width).put("height", o.height).put("codec", o.codec).put("fps", JSONArray(o.fps)))
        }
        val ps = JSONArray()
        for (p in photoSizes) ps.put(JSONObject().put("width", p[0]).put("height", p[1]))
        return JSONObject()
            .put("videoOptions", vo)
            .put("photoSizes", ps)
            .put("isoMin", isoMin)
            .put("isoMax", isoMax)
            .put("shutterMinNs", shutterMinNs)
            .put("shutterMaxNs", shutterMaxNs)
            .put("evMin", evMin)
            .put("evMax", evMax)
            .put("evStep", evStep)
            .put("minFocusDiopters", minFocusDiopters)
            .put("maxZoom", maxZoom)
            .put("wideZoom", wideZoom ?: JSONObject.NULL)
            .put("teleZoom", teleZoom ?: JSONObject.NULL)
            .put("hasFlash", hasFlash)
            .put("wbPresets", JSONArray(wbPresets))
            .put("kelvinMin", kelvinMin)
            .put("kelvinMax", kelvinMax)
            .put("hasStabilization", hasStabilization)
            .put("canFlip", true)
            .put("canFrameMode", true)
            .put("frameRatios", JSONArray(FrameRatio.choices))
            .put("zoomStep", 0.01)
            .put("lockFraming", true)
            .put("maxVideoPhotoFps", 30)
            .put("canBeauty", true)
            .put("canFaceShape", true)
    }

    /** Clamps [s] to values this phone supports. */
    fun sanitize(s: CamSettings): CamSettings {
        var r = s
        if (r.mode != CamSettings.MODE_VIDEO && r.mode != CamSettings.MODE_PHOTO) r = r.copy(mode = CamSettings.MODE_VIDEO)

        val opt = videoOptions.firstOrNull { it.width == r.videoWidth && it.height == r.videoHeight && it.codec == r.codec }
            ?: videoOptions.firstOrNull { it.width == r.videoWidth && it.height == r.videoHeight }
            ?: videoOptions.firstOrNull { it.width == 1920 && it.height == 1080 }
            ?: videoOptions.first()
        val fps = if (r.fps in opt.fps) r.fps else opt.fps.filter { it <= r.fps }.maxOrNull() ?: opt.fps.first()
        r = r.copy(videoWidth = opt.width, videoHeight = opt.height, codec = opt.codec, fps = fps)

        if (photoSizes.none { it[0] == r.photoWidth && it[1] == r.photoHeight }) {
            photoSizes.firstOrNull()?.let { r = r.copy(photoWidth = it[0], photoHeight = it[1]) }
        }

        r = r.copy(zoom = (Math.round(r.zoom * 100) / 100.0).coerceIn(wideZoom ?: 1.0, maxZoom))

        if (r.focusMode != CamSettings.FOCUS_CONTINUOUS && r.focusMode != CamSettings.FOCUS_AUTO && r.focusMode != CamSettings.FOCUS_MANUAL) {
            r = r.copy(focusMode = CamSettings.FOCUS_CONTINUOUS)
        }
        r = r.copy(focusDistance = r.focusDistance.coerceIn(0.0, minFocusDiopters))

        if (r.exposureMode != CamSettings.EXPOSURE_AUTO && r.exposureMode != CamSettings.EXPOSURE_MANUAL) {
            r = r.copy(exposureMode = CamSettings.EXPOSURE_AUTO)
        }
        r = r.copy(
            evIndex = r.evIndex.coerceIn(evMin, evMax),
            iso = r.iso.coerceIn(isoMin, isoMax),
            shutterNs = r.shutterNs.coerceIn(shutterMinNs, shutterMaxNs),
        )

        if (r.wbMode != CamSettings.WB_AUTO && r.wbMode != CamSettings.WB_MANUAL && r.wbMode !in wbPresets) {
            r = r.copy(wbMode = CamSettings.WB_AUTO)
        }
        r = r.copy(wbKelvin = r.wbKelvin.coerceIn(kelvinMin, kelvinMax))

        if (!hasFlash) r = r.copy(torch = false, photoFlash = CamSettings.FLASH_OFF)
        if (r.photoFlash != CamSettings.FLASH_OFF && r.photoFlash != CamSettings.FLASH_ON && r.photoFlash != CamSettings.FLASH_AUTO) {
            r = r.copy(photoFlash = CamSettings.FLASH_OFF)
        }
        if (r.rotation != CamSettings.ROTATION_AUTO && r.rotation !in listOf(0, 90, 180, 270)) r = r.copy(rotation = CamSettings.ROTATION_AUTO)
        if (r.frameMode !in listOf(CamSettings.FRAME_AUTO, CamSettings.FRAME_LANDSCAPE, CamSettings.FRAME_PORTRAIT)) {
            r = r.copy(frameMode = CamSettings.FRAME_AUTO)
        }
        r = if (r.frameRatio in FrameRatio.choices) r.copy(frameMode = FrameRatio.mode(r.frameRatio))
            else r.copy(frameRatio = FrameRatio.NATIVE)
        if (r.frameFit != CamSettings.FRAME_FIT) r = r.copy(frameFit = CamSettings.FRAME_FILL)
        r = r.copy(bitrate = if (r.bitrate <= 0) 0 else r.bitrate.coerceIn(1_000_000, 120_000_000))
        if (!hasStabilization) r = r.copy(stabilization = false)
        if (r.flip != CamSettings.FLIP_HORIZONTAL && r.flip != CamSettings.FLIP_VERTICAL) r = r.copy(flip = CamSettings.FLIP_NONE)
        return r.copy(
            beautySmooth = r.beautySmooth.coerceIn(0, 100),
            beautyBright = r.beautyBright.coerceIn(0, 100),
            beautyRosy = r.beautyRosy.coerceIn(0, 100),
            beautySlim = r.beautySlim.coerceIn(0, 100),
            beautyEyes = r.beautyEyes.coerceIn(0, 100),
            beautyNose = r.beautyNose.coerceIn(0, 100),
            beautyChin = r.beautyChin.coerceIn(-100, 100),
        )
    }
}
