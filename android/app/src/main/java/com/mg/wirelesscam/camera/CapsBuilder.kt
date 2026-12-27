package com.mg.wirelesscam.camera

import android.graphics.ImageFormat
import android.graphics.SurfaceTexture
import android.hardware.camera2.CameraCharacteristics
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import android.hardware.camera2.params.StreamConfigurationMap
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.media.MediaRecorder
import android.util.Range
import android.util.Size
import com.mg.wirelesscam.media.CameraStream
import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.core.Capabilities
import com.mg.wirelesscam.core.VideoOption
import com.mg.wirelesscam.core.fallbackAvcOptions
import kotlin.math.abs
import kotlin.math.roundToInt

/** Static facts about the back camera that the controller needs. */
class CameraInfo(
    val cameraId: String,
    val activeW: Int,
    val activeH: Int,
    val sensorOrientation: Int,
    /** Focal length that selects the main lens (only set when the camera also offers [wideFocal]). */
    val mainFocal: Float,
    /** Focal length that makes the logical camera switch to the ultra-wide lens, or null. */
    val wideFocal: Float?,
    /** Physical camera id -> "wide", "main" or "tele". */
    val lensOfPhysical: Map<String, String>,
    /** Optical stabilization can be turned both on and off. */
    val oisSwitchable: Boolean,
    val maxAeRegions: Int,
    val maxAfRegions: Int,
    /** White-balance preset name -> CONTROL_AWB_MODE_* value. */
    val awbPresets: Map<String, Int>,
    /** 16:9 JPEG size for photos taken in video mode. */
    val snapshotSize: Size?,
    val snapshot43: Size?,
    val videoStreams: List<CameraStream>,
    val photoFpsRange: Range<Int>,
    val preview169: Size,
    val preview43: Size,
    val supportsManualPostProcessing: Boolean,
    val caps: Capabilities,
)

object CapsBuilder {
    private const val HW_FOV_RATIOS = "com.huawei.device.capabilities.hwFovRatioValues"

    private class Phys(val id: String, val focal: Float, val sensorW: Float, val pixels: Long)

    fun build(manager: CameraManager): CameraInfo {
        val back = manager.cameraIdList.filter {
            manager.getCameraCharacteristics(it).get(CameraCharacteristics.LENS_FACING) == CameraMetadata.LENS_FACING_BACK
        }
        if (back.isEmpty()) throw CameraException("没有找到后置摄像头")
        // The back camera that groups the most physical lenses (on the V30: "0" = main + ultra-wide + tele).
        val id = back.maxByOrNull { manager.getCameraCharacteristics(it).physicalCameraIds.size }!!
        val c = manager.getCameraCharacteristics(id)
        val active = c.get(CameraCharacteristics.SENSOR_INFO_ACTIVE_ARRAY_SIZE)!!
        val focals = c.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)?.toList()?.sorted() ?: emptyList()

        val phys = c.physicalCameraIds.mapNotNull { pid ->
            try {
                val pc = manager.getCameraCharacteristics(pid)
                val pa = pc.get(CameraCharacteristics.SENSOR_INFO_PIXEL_ARRAY_SIZE)!!
                Phys(
                    pid,
                    pc.get(CameraCharacteristics.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)!![0],
                    pc.get(CameraCharacteristics.SENSOR_INFO_PHYSICAL_SIZE)!!.width,
                    pa.width.toLong() * pa.height,
                )
            } catch (_: Exception) {
                null
            }
        }
        // The highest-resolution sensor is the main camera.
        val main = phys.maxByOrNull { it.pixels }
        val lensOf = mutableMapOf<String, String>()
        var wideGeom: Double? = null
        var teleGeom: Double? = null
        if (main != null) {
            val mainFov = main.sensorW / main.focal
            for (p in phys) {
                val fov = p.sensorW / p.focal
                lensOf[p.id] = when {
                    p.id == main.id -> "main"
                    fov > mainFov * 1.1 -> "wide".also { wideGeom = mainFov.toDouble() / fov }
                    fov < mainFov / 1.1 -> "tele".also { teleGeom = mainFov.toDouble() / fov }
                    else -> "main"
                }
            }
        }
        val mainFocal = main?.focal ?: focals.lastOrNull() ?: 4f
        val wideFocal = phys.filter { lensOf[it.id] == "wide" }.map { it.focal }
            .firstOrNull { f -> focals.any { abs(it - f) < 0.01f } }

        val vendorRatios = try {
            c.get(CameraCharacteristics.Key(HW_FOV_RATIOS, FloatArray::class.java))?.toList()
        } catch (_: Exception) {
            null
        }
        val wideZoom = if (wideFocal == null) {
            null
        } else {
            vendorRatios?.filter { it < 0.99f }?.minOrNull()?.toDouble() ?: wideGeom?.let { round2(it) }
        }
        val teleZoom = if (!lensOf.containsValue("tele")) {
            null
        } else {
            vendorRatios?.filter { it > 1.01f }?.maxOrNull()?.toDouble() ?: teleGeom?.let { round2(it) }
        }

        val map = c.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP)!!
        val previewSizes = map.getOutputSizes(SurfaceTexture::class.java)?.toList().orEmpty()
        fun previewSize(w: Int, h: Int): Size {
            val exact = Size(w, h)
            if (previewSizes.isEmpty() || exact in previewSizes) return exact
            return previewSizes.filter { it.width <= 1280 && it.height <= 720 }
                .minByOrNull { (if (isRatio(it, w, h)) 0L else 10_000_000L) + abs(area(it) - area(exact)) }
                ?: previewSizes.minByOrNull { area(it) } ?: exact
        }
        val rates = c.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES).orEmpty()
            .filter { it.lower == it.upper }.map { it.upper }.toSet()
        val videoOptions = videoOptions(map, rates)
        if (videoOptions.isEmpty()) throw CameraException("没有可用的录像格式")

        val jpegSizes = map.getOutputSizes(ImageFormat.JPEG)?.toList() ?: emptyList()
        val big43 = jpegSizes.filter { isRatio(it, 4, 3) }.maxByOrNull { area(it) }
        val mid43 = jpegSizes.filter { isRatio(it, 4, 3) && area(it) in 8_000_000L..14_000_000L }.maxByOrNull { area(it) }
        val big169 = jpegSizes.filter { isRatio(it, 16, 9) }.maxByOrNull { area(it) }
        val photoSizes = listOfNotNull(big43, mid43, big169).distinct().map { intArrayOf(it.width, it.height) }

        val awbNames = mapOf(
            CameraMetadata.CONTROL_AWB_MODE_INCANDESCENT to "incandescent",
            CameraMetadata.CONTROL_AWB_MODE_FLUORESCENT to "fluorescent",
            CameraMetadata.CONTROL_AWB_MODE_WARM_FLUORESCENT to "warm-fluorescent",
            CameraMetadata.CONTROL_AWB_MODE_DAYLIGHT to "daylight",
            CameraMetadata.CONTROL_AWB_MODE_CLOUDY_DAYLIGHT to "cloudy",
            CameraMetadata.CONTROL_AWB_MODE_TWILIGHT to "twilight",
            CameraMetadata.CONTROL_AWB_MODE_SHADE to "shade",
        )
        val awbModes = c.get(CameraCharacteristics.CONTROL_AWB_AVAILABLE_MODES)?.toList() ?: emptyList()
        val awbPresets = LinkedHashMap<String, Int>()
        for (m in awbModes) awbNames[m]?.let { awbPresets[it] = m }

        val capsList = c.get(CameraCharacteristics.REQUEST_AVAILABLE_CAPABILITIES)?.toList() ?: emptyList()
        val manualPost = CameraMetadata.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_POST_PROCESSING in capsList
        val isoRange = c.get(CameraCharacteristics.SENSOR_INFO_SENSITIVITY_RANGE) ?: Range(100, 1600)
        val expRange = c.get(CameraCharacteristics.SENSOR_INFO_EXPOSURE_TIME_RANGE) ?: Range(100_000L, 100_000_000L)
        val evRange = c.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_RANGE) ?: Range(0, 0)
        val evStep = c.get(CameraCharacteristics.CONTROL_AE_COMPENSATION_STEP)?.toDouble() ?: 0.0
        val eis = c.get(CameraCharacteristics.CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES)
            ?.contains(CameraMetadata.CONTROL_VIDEO_STABILIZATION_MODE_ON) == true
        val oisModes = c.get(CameraCharacteristics.LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION)?.toList() ?: emptyList()
        val ois = CameraMetadata.LENS_OPTICAL_STABILIZATION_MODE_ON in oisModes
        val oisSwitchable = ois && CameraMetadata.LENS_OPTICAL_STABILIZATION_MODE_OFF in oisModes
        val fpsRanges = c.get(CameraCharacteristics.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES)?.toList() ?: emptyList()
        val photoFps = fpsRanges.filter { it.upper == 30 }.minByOrNull { it.lower } ?: Range(15, 30)

        val caps = Capabilities(
            videoOptions = videoOptions,
            photoSizes = photoSizes,
            isoMin = isoRange.lower,
            isoMax = isoRange.upper,
            shutterMinNs = maxOf(expRange.lower, 125_000L),
            shutterMaxNs = minOf(expRange.upper, 1_000_000_000L),
            evMin = evRange.lower,
            evMax = evRange.upper,
            evStep = evStep,
            minFocusDiopters = (c.get(CameraCharacteristics.LENS_INFO_MINIMUM_FOCUS_DISTANCE) ?: 0f).toDouble(),
            maxZoom = (c.get(CameraCharacteristics.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM) ?: 1f).toDouble(),
            wideZoom = wideZoom,
            teleZoom = teleZoom,
            hasFlash = c.get(CameraCharacteristics.FLASH_INFO_AVAILABLE) == true,
            wbPresets = awbPresets.keys.toList(),
            kelvinMin = if (manualPost) 2500 else 0,
            kelvinMax = if (manualPost) 10000 else 0,
            hasStabilization = eis || oisSwitchable,
        )
        return CameraInfo(
            cameraId = id,
            activeW = active.width(),
            activeH = active.height(),
            sensorOrientation = c.get(CameraCharacteristics.SENSOR_ORIENTATION) ?: 90,
            mainFocal = mainFocal,
            wideFocal = wideFocal,
            lensOfPhysical = lensOf,
            oisSwitchable = oisSwitchable,
            maxAeRegions = c.get(CameraCharacteristics.CONTROL_MAX_REGIONS_AE) ?: 0,
            maxAfRegions = c.get(CameraCharacteristics.CONTROL_MAX_REGIONS_AF) ?: 0,
            awbPresets = awbPresets,
            snapshotSize = big169,
            snapshot43 = mid43 ?: big43,
            videoStreams = previewSizes.mapNotNull { sz ->
                val ns = runCatching { map.getOutputMinFrameDuration(SurfaceTexture::class.java, sz) }.getOrDefault(0L)
                val rate = if (ns > 0) (1e9 / ns).roundToInt() else 30
                // The V30 reports 33.33 ms for all PRIVATE streams. Measured
                // sensor timestamps differ: full 4:3 stalls, one size fails the
                // session, but the square stream delivers the same short edge at
                // 30 fps. Only promote sizes actually verified at 60 fps.
                val available = if (android.os.Build.MODEL == "OXF-AN00") when (sz) {
                    Size(3648,2736), Size(3120,2340) -> return@mapNotNull null
                    Size(3840,2160), Size(1920,1080), Size(1440,1080) -> 60
                    else -> rate
                } else rate
                CameraStream(sz.width, sz.height, available)
            },
            photoFpsRange = photoFps,
            preview169 = previewSize(1280, 720),
            preview43 = previewSize(960, 720),
            supportsManualPostProcessing = manualPost,
            caps = caps,
        )
    }

    private fun videoOptions(map: StreamConfigurationMap, rates: Set<Int>): List<VideoOption> {
        val priv = map.getOutputSizes(MediaRecorder::class.java)?.toSet() ?: emptySet()
        val sizes = listOf(Size(1280, 720), Size(1920, 1080), Size(3840, 2160)).filter { it in priv }
        val codecs = listOf(CamSettings.CODEC_H264 to MediaFormat.MIMETYPE_VIDEO_AVC, CamSettings.CODEC_HEVC to MediaFormat.MIMETYPE_VIDEO_HEVC)
        val out = mutableListOf<VideoOption>()
        for (sz in sizes) {
            for ((name, mime) in codecs) {
                val vc = hardwareEncoder(mime) ?: continue
                if (!vc.isSizeSupported(sz.width, sz.height)) continue
                val fps = mutableListOf<Int>()
                for (f in listOf(24, 25, 30, 60)) {
                    if (vc.areSizeAndRateSupported(sz.width, sz.height, f.toDouble())) fps += f
                }
                if (sz.width == 1920 && sz.height == 1080 && highSpeed120(map, sz) &&
                    vc.areSizeAndRateSupported(sz.width, sz.height, 120.0)
                ) {
                    fps += 120
                }
                if (fps.isNotEmpty()) out += VideoOption(sz.width, sz.height, name, fps)
            }
        }
        if (out.isNotEmpty()) return out
        val avc = MediaFormat.MIMETYPE_VIDEO_AVC
        val software = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.mapNotNull { i ->
            if (!i.isEncoder || i.isHardwareAccelerated || i.supportedTypes.none { it.equals(avc, ignoreCase = true) }) {
                return@mapNotNull null
            }
            runCatching { i.getCapabilitiesForType(avc) }.getOrNull()
                ?.takeIf { MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface in it.colorFormats }
                ?.videoCapabilities
        }
        return fallbackAvcOptions(priv.map { it.width to it.height }.toSet(), rates) { w, h, fps ->
            software.any { it.areSizeAndRateSupported(w, h, fps.toDouble()) }
        }
    }

    private fun highSpeed120(map: StreamConfigurationMap, sz: Size): Boolean = try {
        sz in map.highSpeedVideoSizes && map.getHighSpeedVideoFpsRangesFor(sz).any { it.lower == 120 && it.upper == 120 }
    } catch (_: Exception) {
        false
    }

    fun hardwareEncoderName(mime: String): String? = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.firstOrNull { info ->
        info.isEncoder && info.isHardwareAccelerated && info.supportedTypes.any { it.equals(mime, ignoreCase = true) }
    }?.name

    fun hardwareEncoder(mime: String): MediaCodecInfo.VideoCapabilities? {
        val info = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.firstOrNull { i ->
            i.isEncoder && i.isHardwareAccelerated && i.supportedTypes.any { it.equals(mime, ignoreCase = true) }
        } ?: return null
        return info.getCapabilitiesForType(mime).videoCapabilities
    }

    private fun isRatio(s: Size, a: Int, b: Int) = abs(s.width.toLong() * b - s.height.toLong() * a) <= s.width.toLong() * b / 100

    private fun area(s: Size) = s.width.toLong() * s.height

    private fun round2(x: Double) = (x * 100).roundToInt() / 100.0
}
