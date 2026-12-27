package com.mg.wirelesscam.probe

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.ImageFormat
import android.graphics.Rect
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraConstrainedHighSpeedCaptureSession
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.TotalCaptureResult
import android.hardware.camera2.params.ColorSpaceTransform
import android.hardware.camera2.params.MeteringRectangle
import android.hardware.camera2.params.OutputConfiguration
import android.hardware.camera2.params.RggbChannelVector
import android.hardware.camera2.params.SessionConfiguration
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.AudioTimestamp
import android.media.ImageReader
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.media.MediaRecorder
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.net.wifi.WifiManager
import android.os.BatteryManager
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.PowerManager
import android.os.StatFs
import android.os.SystemClock
import android.util.Range
import android.util.Rational
import android.util.Size
import android.view.Surface
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.Deferred
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.TimeoutCancellationException
import kotlinx.coroutines.delay
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeout
import kotlinx.coroutines.withTimeoutOrNull
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.util.concurrent.Executor
import kotlin.math.log10
import kotlin.math.max
import kotlin.math.sqrt
import android.hardware.camera2.CameraCharacteristics as CC
import android.hardware.camera2.CameraMetadata as CM
import android.hardware.camera2.CaptureRequest as CR
import android.hardware.camera2.CaptureResult as RS

/** Huawei vendor request tags found in this phone's camera HAL (names from `dumpsys media.camera`). */
private object HwKeys {
    private const val P = "com.huawei.capture.metadata."
    val proMode = CR.Key(P + "professionalMode", Byte::class.java)
    val sensorIso = CR.Key(P + "sensorIso", Int::class.java)
    val sensorExposureTime = CR.Key(P + "sensorExposureTime", Int::class.java)
    val sensorWb = CR.Key(P + "sensorWbValue", Int::class.java)
    val manualIso = CR.Key(P + "manualIsoValue", Byte::class.java)
    val manualExposure = CR.Key(P + "manualExposureValue", Byte::class.java)
    val isoIdx = CR.Key(P + "iso", Byte::class.java)
    val hwExposureTime = CR.Key(P + "hw-exposure-time", Rational::class.java)
    val proExposureTime = CR.Key(P + "proExposureTime", Rational::class.java)
    val manualFocusMode = CR.Key(P + "manualFocusMode", Byte::class.java)
    val manualFocusValue = CR.Key(P + "manualFocusValue", Int::class.java)
    val focusVcm = CR.Key(P + "focusVcmValue", Int::class.java)
    val zoomRatio = CR.Key(P + "zoomRatio", Float::class.java)
    val targetZoomRatio = CR.Key(P + "targetZoomRatio", Float::class.java)
    val opticalZoomMode = CR.Key(P + "opticalZoomMode", Byte::class.java)
    val hwVideoFps = CR.Key(P + "hw-video-fps", Int::class.java)
}

private const val AVC = MediaFormat.MIMETYPE_VIDEO_AVC
private const val HEVC = MediaFormat.MIMETYPE_VIDEO_HEVC

class CameraProbe(
    private val ctx: Context,
    private val report: Report,
    private val previewSurface: Deferred<Surface>,
) {
    private val manager = ctx.getSystemService(CameraManager::class.java)
    private val camThread = HandlerThread("probe-cam").apply { start() }
    private val camHandler = Handler(camThread.looper)
    private val camExec = Executor { camHandler.post(it) }
    private val imgThread = HandlerThread("probe-img").apply { start() }
    private val imgHandler = Handler(imgThread.looper)
    private val encThread = HandlerThread("probe-enc").apply { start() }
    private val encHandler = Handler(encThread.looper)
    private val dir = report.dir
    private val openable = mutableMapOf<String, Boolean>()

    private val identity = ColorSpaceTransform(intArrayOf(1, 1, 0, 1, 0, 1, 0, 1, 1, 1, 0, 1, 0, 1, 0, 1, 1, 1))
    private val interesting = Regex("(?i)iso|expo|zoom|physical|focus|vcm|wb|awb|optical|fps|dual|lens|sensor|professional")

    fun close() {
        camThread.quitSafely()
        imgThread.quitSafely()
        encThread.quitSafely()
    }

    /**
     * [suite] "all" runs every test. "video" skips the still-frame tests of the first run (lens
     * selection, manual controls, Huawei vendor tags) and runs only the recording pipeline tests.
     */
    suspend fun runAll(suite: String) {
        step("device", 20_000) { deviceInfo() }
        if (suite == "all") {
            step("enumerate", 30_000) { enumerate() }
            step("encoders", 20_000) { encoders() }
            step("open-each", 60_000) { openEach() }
            step("main-camera", 300_000) { mainCameraTests() }
            step("physical-streams", 150_000) { physicalStreamTests() }
            step("direct-open", 150_000) { directOpenTests() }
            step("audio", 30_000) { audioTests() }
        }
        step("timestamps", 10_000) { timestampSources() }
        if (suite == "pipeline") {
            pipelineTests()
            step("device-end", 10_000) { deviceEnd() }
            return
        }
        step("encoder-config", 30_000) { encoderConfigTest() }
        step("video", 150_000) { videoTests() }
        step("lens-switch", 120_000) { lensSwitchTests() }
        step("direct-lens-video", 150_000) { directLensVideoTests() }
        step("persistent-surface", 60_000) { report.arr("persistentSurface").put(persistentSurfaceTest()) }
        step("manual-exposure-video", 90_000) { manualExposureVideoTests() }
        step("framerate", 90_000) { frameRateTests() }
        step("photo", 60_000) { photoTests() }
        // These two may hang the camera HAL (run 1: a high-speed session made the camera daemon
        // restart), so they run last.
        step("risky-60fps", 60_000) { report.arr("fps60").put(runVideoCombo(VideoCombo("avc1080 fps[60,60]", AVC, 1920, 1080, 20_000_000, null, Range(60, 60)))) }
        step("risky-highspeed", 90_000) { highSpeedTests() }
        step("device-end", 10_000) { deviceEnd() }
    }

    private suspend fun step(name: String, timeoutMs: Long, block: suspend () -> Unit) {
        report.line("=== $name ===")
        val t0 = SystemClock.elapsedRealtime()
        try {
            withTimeout(timeoutMs) { block() }
        } catch (e: TimeoutCancellationException) {
            report.error("$name (timeout)", e)
        } catch (e: CancellationException) {
            throw e
        } catch (e: Throwable) {
            report.error(name, e)
        }
        report.line("--- $name done in ${SystemClock.elapsedRealtime() - t0} ms")
        report.save()
    }

    // ---------------------------------------------------------------- device

    private fun deviceInfo() {
        val o = report.obj("device")
        o.put("model", Build.MODEL).put("manufacturer", Build.MANUFACTURER).put("brand", Build.BRAND)
            .put("sdk", Build.VERSION.SDK_INT).put("release", Build.VERSION.RELEASE).put("display", Build.DISPLAY)
        ctx.getExternalFilesDir(null)?.let { o.put("freeBytes", StatFs(it.path).availableBytes) }
        o.put("thermalStatus", ctx.getSystemService(PowerManager::class.java).currentThermalStatus)
        o.put("batteryPct", ctx.getSystemService(BatteryManager::class.java).getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY))
        try {
            @Suppress("DEPRECATION")
            val wi = ctx.applicationContext.getSystemService(WifiManager::class.java).connectionInfo
            o.put("wifiFreqMHz", wi.frequency).put("wifiLinkMbps", wi.linkSpeed).put("wifiRssi", wi.rssi)
            if (Build.VERSION.SDK_INT >= 30) {
                o.put("wifiStandard", wi.wifiStandard).put("wifiTxMbps", wi.txLinkSpeedMbps).put("wifiRxMbps", wi.rxLinkSpeedMbps)
            }
        } catch (e: Exception) {
            o.put("wifiError", e.toString())
        }
        val cm = ctx.getSystemService(ConnectivityManager::class.java)
        val net = cm.activeNetwork
        val lp = net?.let { cm.getLinkProperties(it) }
        o.put("hasIpv4", lp?.linkAddresses?.any { it.address is java.net.Inet4Address } ?: false)
        o.put("transportWifi", net?.let { cm.getNetworkCapabilities(it)?.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) } ?: false)
        report.line("device: $o")
    }

    private fun deviceEnd() {
        val o = report.obj("deviceEnd")
        o.put("thermalStatus", ctx.getSystemService(PowerManager::class.java).currentThermalStatus)
        o.put("batteryPct", ctx.getSystemService(BatteryManager::class.java).getIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY))
        report.line("device end: $o")
    }

    // ---------------------------------------------------------------- enumerate

    private fun enumerate() {
        val listed = manager.cameraIdList.toList()
        val o = report.obj("cameras")
        o.put("listed", JSONArray(listed))
        report.line("cameraIdList = $listed")
        val details = JSONObject()
        o.put("details", details)
        for (i in 0..9) {
            val id = i.toString()
            val c = try {
                manager.getCameraCharacteristics(id)
            } catch (e: Exception) {
                if (i <= 6) report.line("characteristics($id) failed: ${e.javaClass.simpleName}: ${e.message}")
                details.put(id, JSONObject().put("listed", id in listed).put("charError", e.toString()))
                continue
            }
            val d = describe(c)
            d.put("listed", id in listed)
            details.put(id, d)
            report.line(
                "cam $id listed=${id in listed} ${d.optString("facing")} level=${d.optString("hwLevel")} caps=${d.opt("capabilities")} " +
                    "phys=${d.opt("physicalIds")} focal=${d.opt("focalLengths")} zoomRange=${d.opt("zoomRatioRange")} " +
                    "maxZoom=${d.opt("maxDigitalZoom")} privMaxFps=${d.opt("privMaxFps")} highSpeed=${d.opt("highSpeed")} vendor=${d.opt("vendor")}",
            )
        }
    }

    private val hwc = "com.huawei.device.capabilities."
    private val vendorCharKeys = listOf<Pair<String, Class<*>>>(
        hwc + "hwFovRatioValues" to FloatArray::class.java,
        hwc + "controlZoomRatioNotSupported" to ByteArray::class.java,
        hwc + "professionalModeSupported" to ByteArray::class.java,
        hwc + "manualFocusSupported" to ByteArray::class.java,
        hwc + "opticalZoomThreshold" to ByteArray::class.java,
        hwc + "hwAvailableVideoWideConfigurations" to IntArray::class.java,
        hwc + "hw-sensor-exposure-range" to IntArray::class.java,
        hwc + "hw-sensor-iso-range" to IntArray::class.java,
        hwc + "sensorWbRange" to IntArray::class.java,
    )

    private fun describe(c: CC): JSONObject {
        val d = JSONObject()
        d.put(
            "facing",
            when (c.get(CC.LENS_FACING)) {
                CM.LENS_FACING_BACK -> "back"
                CM.LENS_FACING_FRONT -> "front"
                CM.LENS_FACING_EXTERNAL -> "external"
                else -> "?"
            },
        )
        d.put("hwLevel", hwLevelName(c.get(CC.INFO_SUPPORTED_HARDWARE_LEVEL)))
        d.put("capabilities", JSONArray(c.get(CC.REQUEST_AVAILABLE_CAPABILITIES)?.map { capName(it) } ?: emptyList<String>()))
        d.put("physicalIds", JSONArray(c.physicalCameraIds.toList()))
        d.put("focalLengths", fmtVal(c.get(CC.LENS_INFO_AVAILABLE_FOCAL_LENGTHS)))
        d.put("apertures", fmtVal(c.get(CC.LENS_INFO_AVAILABLE_APERTURES)))
        d.put("sensorSize", c.get(CC.SENSOR_INFO_PHYSICAL_SIZE)?.toString())
        d.put("pixelArray", c.get(CC.SENSOR_INFO_PIXEL_ARRAY_SIZE)?.toString())
        d.put("activeArray", c.get(CC.SENSOR_INFO_ACTIVE_ARRAY_SIZE)?.toString())
        if (Build.VERSION.SDK_INT >= 30) d.put("zoomRatioRange", c.get(CC.CONTROL_ZOOM_RATIO_RANGE)?.toString())
        d.put("maxDigitalZoom", c.get(CC.SCALER_AVAILABLE_MAX_DIGITAL_ZOOM)?.toDouble())
        d.put("aeModes", fmtVal(c.get(CC.CONTROL_AE_AVAILABLE_MODES)))
        d.put("afModes", fmtVal(c.get(CC.CONTROL_AF_AVAILABLE_MODES)))
        d.put("awbModes", fmtVal(c.get(CC.CONTROL_AWB_AVAILABLE_MODES)))
        d.put("aeCompRange", c.get(CC.CONTROL_AE_COMPENSATION_RANGE)?.toString())
        d.put("aeCompStep", c.get(CC.CONTROL_AE_COMPENSATION_STEP)?.toString())
        d.put("fpsRanges", JSONArray(c.get(CC.CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES)?.map { it.toString() } ?: emptyList<String>()))
        d.put("isoRange", c.get(CC.SENSOR_INFO_SENSITIVITY_RANGE)?.toString())
        d.put("exposureRange", c.get(CC.SENSOR_INFO_EXPOSURE_TIME_RANGE)?.toString())
        d.put("minFocusDist", c.get(CC.LENS_INFO_MINIMUM_FOCUS_DISTANCE)?.toDouble())
        d.put("flash", c.get(CC.FLASH_INFO_AVAILABLE))
        d.put("ois", fmtVal(c.get(CC.LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION)))
        d.put("eis", fmtVal(c.get(CC.CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES)))
        d.put("maxRegions", "ae=${c.get(CC.CONTROL_MAX_REGIONS_AE)} af=${c.get(CC.CONTROL_MAX_REGIONS_AF)} awb=${c.get(CC.CONTROL_MAX_REGIONS_AWB)}")
        d.put("sensorOrientation", c.get(CC.SENSOR_ORIENTATION))
        val map = c.get(CC.SCALER_STREAM_CONFIGURATION_MAP)
        if (map != null) {
            d.put("videoSizes", JSONArray(map.getOutputSizes(MediaRecorder::class.java)?.map { it.toString() } ?: emptyList<String>()))
            d.put("yuvSizes", JSONArray(map.getOutputSizes(ImageFormat.YUV_420_888)?.map { it.toString() } ?: emptyList<String>()))
            d.put("jpegSizes", JSONArray(map.getOutputSizes(ImageFormat.JPEG)?.map { it.toString() } ?: emptyList<String>()))
            val dur = JSONObject()
            for (s in listOf(Size(3840, 2160), Size(1920, 1080), Size(1280, 720))) {
                try {
                    val ns = map.getOutputMinFrameDuration(MediaRecorder::class.java, s)
                    dur.put(s.toString(), if (ns > 0) r2(1e9 / ns) else 0.0)
                } catch (e: Exception) {
                    dur.put(s.toString(), "n/a")
                }
            }
            d.put("privMaxFps", dur)
            val hs = JSONObject()
            for (s in map.highSpeedVideoSizes) hs.put(s.toString(), JSONArray(map.getHighSpeedVideoFpsRangesFor(s).map { it.toString() }))
            d.put("highSpeed", hs)
        }
        d.put("requestKeys", JSONArray(c.availableCaptureRequestKeys.map { it.name }))
        d.put("sessionKeys", JSONArray(c.availableSessionKeys.map { it.name }))
        d.put("physicalRequestKeys", JSONArray(c.availablePhysicalCameraRequestKeys?.map { it.name } ?: emptyList<String>()))
        d.put("resultKeyCount", c.availableCaptureResultKeys.size)
        val v = JSONObject()
        for ((name, cls) in vendorCharKeys) {
            try {
                @Suppress("UNCHECKED_CAST")
                val k = CC.Key(name, cls as Class<Any>)
                c.get(k)?.let { v.put(name.substringAfterLast('.'), fmtVal(it)) }
            } catch (e: Exception) {
                v.put(name.substringAfterLast('.'), "err: ${e.javaClass.simpleName}")
            }
        }
        d.put("vendor", v)
        return d
    }

    private fun hwLevelName(l: Int?) = when (l) {
        CM.INFO_SUPPORTED_HARDWARE_LEVEL_LEGACY -> "LEGACY"
        CM.INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED -> "LIMITED"
        CM.INFO_SUPPORTED_HARDWARE_LEVEL_FULL -> "FULL"
        CM.INFO_SUPPORTED_HARDWARE_LEVEL_3 -> "LEVEL_3"
        CM.INFO_SUPPORTED_HARDWARE_LEVEL_EXTERNAL -> "EXTERNAL"
        else -> "?$l"
    }

    private fun capName(c: Int) = when (c) {
        CM.REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE -> "BACKWARD_COMPATIBLE"
        CM.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR -> "MANUAL_SENSOR"
        CM.REQUEST_AVAILABLE_CAPABILITIES_MANUAL_POST_PROCESSING -> "MANUAL_POST_PROCESSING"
        CM.REQUEST_AVAILABLE_CAPABILITIES_RAW -> "RAW"
        CM.REQUEST_AVAILABLE_CAPABILITIES_PRIVATE_REPROCESSING -> "PRIVATE_REPROCESSING"
        CM.REQUEST_AVAILABLE_CAPABILITIES_READ_SENSOR_SETTINGS -> "READ_SENSOR_SETTINGS"
        CM.REQUEST_AVAILABLE_CAPABILITIES_BURST_CAPTURE -> "BURST_CAPTURE"
        CM.REQUEST_AVAILABLE_CAPABILITIES_YUV_REPROCESSING -> "YUV_REPROCESSING"
        CM.REQUEST_AVAILABLE_CAPABILITIES_DEPTH_OUTPUT -> "DEPTH_OUTPUT"
        CM.REQUEST_AVAILABLE_CAPABILITIES_CONSTRAINED_HIGH_SPEED_VIDEO -> "CONSTRAINED_HIGH_SPEED_VIDEO"
        CM.REQUEST_AVAILABLE_CAPABILITIES_MOTION_TRACKING -> "MOTION_TRACKING"
        CM.REQUEST_AVAILABLE_CAPABILITIES_LOGICAL_MULTI_CAMERA -> "LOGICAL_MULTI_CAMERA"
        CM.REQUEST_AVAILABLE_CAPABILITIES_MONOCHROME -> "MONOCHROME"
        CM.REQUEST_AVAILABLE_CAPABILITIES_SECURE_IMAGE_DATA -> "SECURE_IMAGE_DATA"
        CM.REQUEST_AVAILABLE_CAPABILITIES_SYSTEM_CAMERA -> "SYSTEM_CAMERA"
        CM.REQUEST_AVAILABLE_CAPABILITIES_OFFLINE_PROCESSING -> "OFFLINE_PROCESSING"
        else -> "CAP_$c"
    }

    // ---------------------------------------------------------------- encoders

    private fun encoders() {
        val arr = report.arr("encoders")
        for (info in MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos) {
            if (!info.isEncoder) continue
            for (type in info.supportedTypes) {
                if (!(type.startsWith("video/") || type == MediaFormat.MIMETYPE_AUDIO_AAC)) continue
                val caps = info.getCapabilitiesForType(type)
                val o = JSONObject().put("name", info.name).put("type", type).put("hw", info.isHardwareAccelerated)
                    .put("maxInstances", caps.maxSupportedInstances)
                caps.videoCapabilities?.let { v ->
                    o.put("widths", v.supportedWidths.toString()).put("heights", v.supportedHeights.toString())
                        .put("bitrate", v.bitrateRange.toString())
                    val sz = JSONObject()
                    for ((w, h) in listOf(3840 to 2160, 1920 to 1080, 1280 to 720)) {
                        val ok = v.isSizeSupported(w, h)
                        val rates = if (ok) runCatching { v.getSupportedFrameRatesFor(w, h).toString() }.getOrDefault("?") else "-"
                        val ach = if (ok) runCatching { v.getAchievableFrameRatesFor(w, h)?.toString() ?: "null" }.getOrDefault("?") else "-"
                        sz.put(
                            "${w}x$h",
                            "ok=$ok rates=$rates achievable=$ach 60=${v.areSizeAndRateSupported(w, h, 60.0)} 120=${v.areSizeAndRateSupported(w, h, 120.0)}",
                        )
                    }
                    o.put("sizes", sz)
                }
                caps.encoderCapabilities?.let { e ->
                    o.put("cbr", e.isBitrateModeSupported(MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR))
                        .put("vbr", e.isBitrateModeSupported(MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR))
                        .put("cq", e.isBitrateModeSupported(MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CQ))
                }
                if (Build.VERSION.SDK_INT >= 30) {
                    o.put("lowLatency", caps.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency))
                }
                o.put("profiles", JSONArray(caps.profileLevels.map { "${it.profile}/${it.level}" }.distinct()))
                arr.put(o)
                report.line("enc ${info.name} $type hw=${info.isHardwareAccelerated} inst=${caps.maxSupportedInstances} ${o.opt("sizes") ?: ""}")
            }
        }
    }

    private fun hasEncoder(mime: String) = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.any {
        it.isEncoder && it.supportedTypes.any { t -> t.equals(mime, ignoreCase = true) }
    }

    // ---------------------------------------------------------------- open each id

    private suspend fun openEach() {
        val o = report.obj("openTest")
        for (i in 0..6) {
            val id = i.toString()
            val t0 = SystemClock.elapsedRealtime()
            val msg = try {
                val cam = withTimeout(4000) { manager.openCam(id, camExec) }
                val ms = SystemClock.elapsedRealtime() - t0
                cam.close()
                openable[id] = true
                "opened in $ms ms"
            } catch (e: TimeoutCancellationException) {
                "timeout"
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                "${e.javaClass.simpleName}: ${e.message}"
            }
            o.put(id, msg)
            report.line("open $id -> $msg")
        }
    }

    // ---------------------------------------------------------------- rig + cases

    private inner class Rig(
        val cam: Cam,
        val session: CameraCaptureSession,
        val grabber: FrameGrabber,
        val targets: List<Surface>,
        val out: JSONArray,
    ) {
        val tracker = ResultTracker()
        var lastResult: TotalCaptureResult? = null

        suspend fun case(
            label: String,
            settle: Long = 1500,
            snap: Boolean = true,
            dumpAll: Boolean = false,
            m: (CR.Builder) -> Unit,
        ): JSONObject {
            val o = runCase(this, label, settle, snap, dumpAll, m)
            out.put(o)
            return o
        }
    }

    private suspend fun withRig(cameraId: String, out: JSONArray, physicalId: String? = null, block: suspend (Rig) -> Unit) {
        val cam = manager.openCam(cameraId, camExec)
        val grabber = FrameGrabber(640, 480, imgHandler)
        try {
            val oc = OutputConfiguration(grabber.surface)
            if (physicalId != null) oc.setPhysicalCameraId(physicalId)
            val session = cam.createSession(listOf(oc), camExec)
            block(Rig(cam, session, grabber, listOf(grabber.surface), out))
        } finally {
            cam.close()
            grabber.close()
        }
    }

    private suspend fun runCase(rig: Rig, label: String, settle: Long, snap: Boolean, dumpAll: Boolean, m: (CR.Builder) -> Unit): JSONObject {
        val o = JSONObject().put("label", label)
        try {
            val b = rig.cam.device.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW)
            rig.targets.forEach { b.addTarget(it) }
            m(b)
            rig.tracker.reset()
            rig.session.setRepeatingRequest(b.build(), rig.tracker, camHandler)
            delay(settle)
            val f = rig.grabber.grab()
            val st = withContext(Dispatchers.Default) { f.stats() }
            o.put("luma", r2(st.luma)).put("r", r2(st.r)).put("g", r2(st.g)).put("b", r2(st.b))
                .put("rOverB", r3(st.r / max(st.b, 1.0))).put("sharp", r2(st.sharp))
            o.put("fps", r2(rig.tracker.fps())).put("failures", rig.tracker.failed.get())
            val res = rig.tracker.last
            rig.lastResult = res
            if (res != null) o.put("result", resultSummary(res, dumpAll))
            if (snap) {
                val name = "img_" + label.replace(Regex("[^A-Za-z0-9._+-]"), "_") + ".jpg"
                withContext(Dispatchers.Default) { f.toJpeg(File(dir, name)) }
                o.put("img", name)
            }
        } catch (e: TimeoutCancellationException) {
            o.put("error", "timeout waiting for a frame")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", e.toString())
        }
        report.line(caseLine(o))
        return o
    }

    private fun caseLine(o: JSONObject): String {
        val sb = StringBuilder(o.optString("label")).append(": ")
        if (o.has("error")) sb.append("ERROR ").append(o.optString("error")).append(' ')
        if (o.has("luma")) {
            sb.append("Y=").append(o.opt("luma")).append(" R/B=").append(o.opt("rOverB"))
                .append(" sharp=").append(o.opt("sharp")).append(" fps=").append(o.opt("fps"))
        }
        val r = o.optJSONObject("result")
        if (r != null) {
            for (k in listOf("exp", "iso", "frameDur", "focusDist", "focal", "afState", "aeState", "awbMode", "ccGains", "crop", "zoomRatio", "activePhysical", "physicalResults")) {
                if (r.has(k)) sb.append(' ').append(k).append('=').append(r.opt(k))
            }
            r.optJSONObject("vendor")?.let { sb.append(" vendor=").append(it.toString().take(400)) }
        }
        return sb.toString()
    }

    private fun resultSummary(r: TotalCaptureResult, dumpAll: Boolean): JSONObject {
        val o = JSONObject()
        fun <T> put(name: String, k: RS.Key<T>) {
            try {
                r.get(k)?.let { o.put(name, fmtVal(it)) }
            } catch (_: Exception) {
            }
        }
        put("exp", RS.SENSOR_EXPOSURE_TIME)
        put("iso", RS.SENSOR_SENSITIVITY)
        put("frameDur", RS.SENSOR_FRAME_DURATION)
        put("focusDist", RS.LENS_FOCUS_DISTANCE)
        put("focal", RS.LENS_FOCAL_LENGTH)
        put("lensState", RS.LENS_STATE)
        put("ois", RS.LENS_OPTICAL_STABILIZATION_MODE)
        put("aeMode", RS.CONTROL_AE_MODE)
        put("aeState", RS.CONTROL_AE_STATE)
        put("aeComp", RS.CONTROL_AE_EXPOSURE_COMPENSATION)
        put("aeLock", RS.CONTROL_AE_LOCK)
        put("fpsRange", RS.CONTROL_AE_TARGET_FPS_RANGE)
        put("afMode", RS.CONTROL_AF_MODE)
        put("afState", RS.CONTROL_AF_STATE)
        put("awbMode", RS.CONTROL_AWB_MODE)
        put("awbState", RS.CONTROL_AWB_STATE)
        put("eis", RS.CONTROL_VIDEO_STABILIZATION_MODE)
        put("ccMode", RS.COLOR_CORRECTION_MODE)
        put("ccGains", RS.COLOR_CORRECTION_GAINS)
        put("crop", RS.SCALER_CROP_REGION)
        put("flashState", RS.FLASH_STATE)
        put("activePhysical", RS.LOGICAL_MULTI_CAMERA_ACTIVE_PHYSICAL_ID)
        if (Build.VERSION.SDK_INT >= 30) put("zoomRatio", RS.CONTROL_ZOOM_RATIO)
        val pr = r.physicalCameraResults
        if (pr.isNotEmpty()) o.put("physicalResults", JSONArray(pr.keys.toList()))
        val v = JSONObject()
        for (k in r.keys) {
            val n = k.name
            if (!n.startsWith("com.huawei")) continue
            if (!dumpAll && !interesting.containsMatchIn(n)) continue
            try {
                @Suppress("UNCHECKED_CAST")
                val value = fmtVal(r.get(k as RS.Key<Any>))
                val s = value.toString()
                v.put(n.removePrefix("com.huawei.capture.metadata."), if (s.length <= 160) value else "len=${s.length}")
            } catch (_: Exception) {
            }
        }
        if (v.length() > 0) o.put("vendor", v)
        if (dumpAll) o.put("allKeys", JSONArray(r.keys.map { it.name }))
        return o
    }

    /** Crop rectangle in active-array coordinates for a digital zoom factor [z]. */
    private fun centerCrop(a: Rect, z: Float): Rect {
        val w = (a.width() / z).toInt()
        val h = (a.height() / z).toInt()
        val l = (a.width() - w) / 2
        val t = (a.height() - h) / 2
        return Rect(l, t, l + w, t + h)
    }

    // ---------------------------------------------------------------- main camera (logical id 0)

    private suspend fun mainCameraTests() {
        val chars = manager.getCameraCharacteristics("0")
        val active = chars.get(CC.SENSOR_INFO_ACTIVE_ARRAY_SIZE)!!
        withRig("0", report.arr("mainCases")) { rig ->
            rig.case("auto", 2500, dumpAll = true) { it.set(CR.CONTROL_AF_MODE, CM.CONTROL_AF_MODE_CONTINUOUS_PICTURE) }
            val baseTransform = rig.lastResult?.get(RS.COLOR_CORRECTION_TRANSFORM)

            // Lens selection / zoom through the standard API.
            rig.case("focal_1.78") { it.set(CR.LENS_FOCAL_LENGTH, 1.78f) }
            rig.case("focal_5.58") { it.set(CR.LENS_FOCAL_LENGTH, 5.58f) }
            if (Build.VERSION.SDK_INT >= 30) {
                for (z in listOf(2f, 3f, 5f, 10f)) rig.case("zoomratio_$z") { it.set(CR.CONTROL_ZOOM_RATIO, z) }
            }
            for (z in listOf(2f, 3f, 5f, 10f)) rig.case("crop_${z}x") { it.set(CR.SCALER_CROP_REGION, centerCrop(active, z)) }

            // Exposure compensation and AE lock.
            for (ev in listOf(-4, 0, 4)) rig.case("aecomp_$ev", snap = false) { it.set(CR.CONTROL_AE_EXPOSURE_COMPENSATION, ev) }
            rig.case("aelock", snap = false) { it.set(CR.CONTROL_AE_LOCK, true) }

            // Manual exposure through the standard API.
            for ((exp, iso) in listOf(10_000_000L to 100, 10_000_000L to 800, 30_000_000L to 100, 1_000_000L to 1600)) {
                rig.case("std_exp${exp / 1000}us_iso$iso", snap = false) {
                    it.set(CR.CONTROL_AE_MODE, CM.CONTROL_AE_MODE_OFF)
                    it.set(CR.SENSOR_EXPOSURE_TIME, exp)
                    it.set(CR.SENSOR_SENSITIVITY, iso)
                    it.set(CR.SENSOR_FRAME_DURATION, 33_333_333L)
                }
            }

            // Manual focus through the standard API (diopters; 0 = infinity).
            for (d in listOf(0f, 1f, 4f, 10f)) {
                rig.case("std_focus_$d") {
                    it.set(CR.CONTROL_AF_MODE, CM.CONTROL_AF_MODE_OFF)
                    it.set(CR.LENS_FOCUS_DISTANCE, d)
                }
            }

            // White balance presets.
            val awb = listOf(
                "auto" to CM.CONTROL_AWB_MODE_AUTO,
                "incandescent" to CM.CONTROL_AWB_MODE_INCANDESCENT,
                "fluorescent" to CM.CONTROL_AWB_MODE_FLUORESCENT,
                "daylight" to CM.CONTROL_AWB_MODE_DAYLIGHT,
                "cloudy" to CM.CONTROL_AWB_MODE_CLOUDY_DAYLIGHT,
            )
            for ((n, mode) in awb) rig.case("awb_$n", snap = false) { it.set(CR.CONTROL_AWB_MODE, mode) }

            // Manual white balance through color-correction gains.
            for ((n, g) in listOf("warm" to RggbChannelVector(2.6f, 1f, 1f, 1.3f), "cool" to RggbChannelVector(1.3f, 1f, 1f, 2.6f))) {
                rig.case("std_wbgains_$n", snap = false) {
                    it.set(CR.CONTROL_AWB_MODE, CM.CONTROL_AWB_MODE_OFF)
                    it.set(CR.COLOR_CORRECTION_MODE, CM.COLOR_CORRECTION_MODE_TRANSFORM_MATRIX)
                    it.set(CR.COLOR_CORRECTION_GAINS, g)
                    it.set(CR.COLOR_CORRECTION_TRANSFORM, baseTransform ?: identity)
                }
            }

            rig.case("stab_on", snap = false) {
                it.set(CR.CONTROL_VIDEO_STABILIZATION_MODE, CM.CONTROL_VIDEO_STABILIZATION_MODE_ON)
                it.set(CR.LENS_OPTICAL_STABILIZATION_MODE, CM.LENS_OPTICAL_STABILIZATION_MODE_ON)
            }
            tapToFocus(rig, active)
        }

        // Huawei vendor tags, in a fresh session so any sticky vendor state cannot affect the standard tests.
        withRig("0", report.arr("vendorCases")) { rig ->
            rig.case("v_base", 2000) { }
            rig.case("hw_zoomRatio_0.6") { it.set(HwKeys.zoomRatio, 0.6f) }
            rig.case("hw_zoomRatio_3") { it.set(HwKeys.zoomRatio, 3f) }
            rig.case("hw_targetZoom_0.6") {
                it.set(HwKeys.targetZoomRatio, 0.6f)
                it.set(HwKeys.zoomRatio, 0.6f)
            }
            rig.case("hw_optical_crop3") {
                it.set(HwKeys.opticalZoomMode, 1.toByte())
                it.set(CR.SCALER_CROP_REGION, centerCrop(active, 3f))
            }
            rig.case("hw_optical_zoom3") {
                it.set(HwKeys.opticalZoomMode, 1.toByte())
                it.set(HwKeys.zoomRatio, 3f)
            }
            for ((iso, exp) in listOf(100 to 10000, 1600 to 10000, 100 to 40000)) {
                rig.case("hw_pro_iso${iso}_exp$exp", snap = false) {
                    it.set(HwKeys.proMode, 1.toByte())
                    it.set(HwKeys.sensorIso, iso)
                    it.set(HwKeys.sensorExposureTime, exp)
                }
            }
            for ((iso, exp) in listOf(100 to 10000, 1600 to 10000)) {
                rig.case("hw_manual_iso${iso}_exp$exp", snap = false) {
                    it.set(HwKeys.manualIso, 1.toByte())
                    it.set(HwKeys.manualExposure, 1.toByte())
                    it.set(HwKeys.sensorIso, iso)
                    it.set(HwKeys.sensorExposureTime, exp)
                }
            }
            for (idx in listOf(2, 7)) rig.case("hw_isoIdx_$idx", snap = false) { it.set(HwKeys.isoIdx, idx.toByte()) }
            for (d in listOf(100, 10)) {
                rig.case("hw_pro_hwexp_1_$d", snap = false) {
                    it.set(HwKeys.proMode, 1.toByte())
                    it.set(HwKeys.hwExposureTime, Rational(1, d))
                }
            }
            for (d in listOf(100, 10)) {
                rig.case("hw_pro_proexp_1_$d", snap = false) {
                    it.set(HwKeys.proMode, 1.toByte())
                    it.set(HwKeys.proExposureTime, Rational(1, d))
                }
            }
            for (k in listOf(3000, 8000)) {
                rig.case("hw_pro_wb_$k", snap = false) {
                    it.set(HwKeys.proMode, 1.toByte())
                    it.set(HwKeys.sensorWb, k)
                }
            }
            for (vcm in listOf(0, 1023)) {
                rig.case("hw_mf_vcm$vcm") {
                    it.set(HwKeys.manualFocusMode, 1.toByte())
                    it.set(HwKeys.manualFocusValue, vcm)
                }
            }
            for (vcm in listOf(0, 1023)) {
                rig.case("hw_pro_focusVcm$vcm") {
                    it.set(HwKeys.proMode, 1.toByte())
                    it.set(HwKeys.focusVcm, vcm)
                }
            }
            rig.case("v_base_after", 2000) { }
        }
    }

    private suspend fun tapToFocus(rig: Rig, active: Rect) {
        val o = JSONObject().put("label", "tap_to_focus")
        try {
            val region = MeteringRectangle(centerCrop(active, 8f), MeteringRectangle.METERING_WEIGHT_MAX)
            val b = rig.cam.device.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW)
            rig.targets.forEach { b.addTarget(it) }
            b.set(CR.CONTROL_AF_MODE, CM.CONTROL_AF_MODE_AUTO)
            b.set(CR.CONTROL_AF_REGIONS, arrayOf(region))
            b.set(CR.CONTROL_AE_REGIONS, arrayOf(region))
            rig.tracker.reset()
            rig.session.setRepeatingRequest(b.build(), rig.tracker, camHandler)
            delay(600)
            b.set(CR.CONTROL_AF_TRIGGER, CM.CONTROL_AF_TRIGGER_START)
            val t0 = SystemClock.elapsedRealtime()
            rig.session.capture(b.build(), rig.tracker, camHandler)
            val r = rig.tracker.await(5000) {
                val s = it.get(RS.CONTROL_AF_STATE)
                s == CM.CONTROL_AF_STATE_FOCUSED_LOCKED || s == CM.CONTROL_AF_STATE_NOT_FOCUSED_LOCKED
            }
            o.put("ms", SystemClock.elapsedRealtime() - t0)
            o.put("afState", r?.get(RS.CONTROL_AF_STATE) ?: "timeout")
            o.put("focusDist", r?.get(RS.LENS_FOCUS_DISTANCE)?.toDouble() ?: JSONObject.NULL)
            b.set(CR.CONTROL_AF_TRIGGER, CM.CONTROL_AF_TRIGGER_CANCEL)
            rig.session.capture(b.build(), rig.tracker, camHandler)
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", e.toString())
        }
        rig.out.put(o)
        report.line("tap_to_focus: $o")
    }

    // ---------------------------------------------------------------- physical streams of logical camera 0

    private suspend fun physicalStreamTests() {
        val phys = manager.getCameraCharacteristics("0").physicalCameraIds.toList()
        val o = report.obj("physicalStreams")
        report.line("physical ids of camera 0: $phys")
        for (pid in phys) {
            val res = JSONObject()
            o.put(pid, res)
            val arr = JSONArray()
            res.put("cases", arr)
            try {
                withRig("0", arr, physicalId = pid) { rig -> rig.case("phys_$pid", 2000) { } }
            } catch (e: CancellationException) {
                if (e !is TimeoutCancellationException) throw e
                res.put("error", e.toString())
            } catch (e: Exception) {
                res.put("error", e.toString())
                report.line("phys $pid yuv: ERROR $e")
            }
            res.put("enc1080", runVideoCombo(VideoCombo("avc1080+avc720", AVC, 1920, 1080, 16_000_000, null), physicalId = pid))
            if (pid == "4") {
                res.put("enc2160", runVideoCombo(VideoCombo("avc2160+avc720", AVC, 3840, 2160, 40_000_000, null), physicalId = pid))
            }
        }
    }

    // ---------------------------------------------------------------- open hidden ids directly

    private suspend fun directOpenTests() {
        val arr = report.arr("directOpen")
        for (id in listOf("2", "4", "6", "3", "5")) {
            if (openable[id] != true) {
                report.line("direct $id: not openable, skipped")
                continue
            }
            try {
                withRig(id, arr) { rig -> rig.case("direct_$id", 2000) { } }
            } catch (e: CancellationException) {
                if (e !is TimeoutCancellationException) throw e
                arr.put(JSONObject().put("label", "direct_$id").put("error", e.toString()))
            } catch (e: Exception) {
                arr.put(JSONObject().put("label", "direct_$id").put("error", e.toString()))
                report.line("direct $id: ERROR $e")
            }
            if (id == "4" || id == "6") {
                arr.put(runVideoCombo(VideoCombo("direct$id avc1080+avc720", AVC, 1920, 1080, 16_000_000, null), cameraId = id))
            }
        }
    }

    // ---------------------------------------------------------------- video encoding combos

    private data class VideoCombo(
        val label: String,
        val mime: String,
        val w: Int,
        val h: Int,
        val bitrate: Int,
        val jpeg: Size?,
        val fpsRange: Range<Int> = Range(30, 30),
        val withPreview: Boolean = true,
    )

    private fun errText(stage: String, e: Throwable) = "$stage: " + e.stackTraceToString().take(1500)

    private fun timestampSources() {
        val o = report.obj("timestampSource")
        for (id in listOf("0", "2", "4", "6")) {
            val src = manager.getCameraCharacteristics(id).get(CC.SENSOR_INFO_TIMESTAMP_SOURCE)
            o.put(id, if (src == CM.SENSOR_INFO_TIMESTAMP_SOURCE_REALTIME) "REALTIME" else "UNKNOWN($src)")
        }
        report.line("timestamp source: $o")
    }

    private fun encoderConfigTest() {
        val arr = report.arr("encoderConfig")
        val avcVariants = mutableListOf<Pair<String, (MediaFormat) -> Unit>>(
            "plain" to { _ -> },
            "priority-realtime" to { f -> f.setInteger(MediaFormat.KEY_PRIORITY, 0) },
            "prepend-sps-pps" to { f -> f.setInteger(MediaFormat.KEY_PREPEND_HEADER_TO_SYNC_FRAMES, 1) },
            "cbr" to { f -> f.setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR) },
            "baseline" to { f ->
                f.setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline)
                f.setInteger(MediaFormat.KEY_LEVEL, MediaCodecInfo.CodecProfileLevel.AVCLevel31)
            },
            "high" to { f ->
                f.setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileHigh)
                f.setInteger(MediaFormat.KEY_LEVEL, MediaCodecInfo.CodecProfileLevel.AVCLevel41)
            },
            "no-b-frames" to { f -> f.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0) },
            "max-fps-to-encoder" to { f -> f.setFloat(MediaFormat.KEY_MAX_FPS_TO_ENCODER, 30f) },
            "repeat-previous" to { f -> f.setLong(MediaFormat.KEY_REPEAT_PREVIOUS_FRAME_AFTER, 100_000L) },
        )
        if (Build.VERSION.SDK_INT >= 30) {
            avcVariants.add("low-latency" to { f -> f.setInteger(MediaFormat.KEY_LOW_LATENCY, 1) })
        }
        for ((label, extra) in avcVariants) arr.put(tryConfigure("avc720 $label", AVC, 1280, 720, 2_500_000, extra))
        val hevcVariants = listOf<Pair<String, (MediaFormat) -> Unit>>(
            "vbr" to { f -> f.setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR) },
            "cbr" to { f -> f.setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR) },
        )
        for ((label, extra) in hevcVariants) arr.put(tryConfigure("hevc2160 $label", HEVC, 3840, 2160, 40_000_000, extra))
    }

    private fun tryConfigure(label: String, mime: String, w: Int, h: Int, bitrate: Int, extra: (MediaFormat) -> Unit): JSONObject {
        val o = JSONObject().put("label", label)
        try {
            EncoderCounter(label, mime, w, h, 30, bitrate, encHandler, extra = extra).release()
            o.put("ok", true)
        } catch (e: Exception) {
            o.put("ok", false).put("error", errText("configure", e))
        }
        report.line("encoder config $label: ok=${o.opt("ok")} ${o.optString("error").take(160)}")
        return o
    }

    private suspend fun videoTests() {
        val arr = report.arr("videoCombos")
        arr.put(runVideoCombo(VideoCombo("avc1080+avc720", AVC, 1920, 1080, 16_000_000, null)))
        arr.put(runVideoCombo(VideoCombo("avc1080+avc720+jpeg1080", AVC, 1920, 1080, 16_000_000, Size(1920, 1080))))
        arr.put(runVideoCombo(VideoCombo("hevc2160+avc720+jpeg2160", HEVC, 3840, 2160, 40_000_000, Size(3840, 2160))))
        arr.put(runVideoCombo(VideoCombo("avc2160+avc720+jpeg2160", AVC, 3840, 2160, 50_000_000, Size(3840, 2160))))
        arr.put(runVideoCombo(VideoCombo("hevc1080+avc720", HEVC, 1920, 1080, 12_000_000, null)))
        // JPEG larger than the recording size while recording (not a guaranteed stream combination).
        arr.put(runVideoCombo(VideoCombo("hevc2160+avc720+jpeg10mp", HEVC, 3840, 2160, 40_000_000, Size(3648, 2736))))
        arr.put(runVideoCombo(VideoCombo("avc1080+avc720+jpeg40mp", AVC, 1920, 1080, 16_000_000, Size(7296, 5472))))
    }

    private suspend fun runVideoCombo(
        c: VideoCombo,
        physicalId: String? = null,
        cameraId: String = "0",
        vendor: (CR.Builder) -> Unit = {},
    ): JSONObject {
        val o = JSONObject().put(
            "label",
            c.label + (physicalId?.let { " @phys$it" } ?: "") + (if (cameraId != "0") " @cam$cameraId" else ""),
        )
        var cam: Cam? = null
        var rec: EncoderCounter? = null
        var prev: EncoderCounter? = null
        var jpeg: ImageReader? = null
        var stage = "rec encoder"
        try {
            val r = EncoderCounter("rec", c.mime, c.w, c.h, c.fpsRange.upper, c.bitrate, encHandler).also { rec = it }
            stage = "preview encoder"
            val p = if (c.withPreview) EncoderCounter("prev", AVC, 1280, 720, 30, 2_500_000, encHandler).also { prev = it } else null
            stage = "jpeg reader"
            val j = c.jpeg?.let { ImageReader.newInstance(it.width, it.height, ImageFormat.JPEG, 2) }.also { jpeg = it }
            stage = "open camera $cameraId"
            val camera = manager.openCam(cameraId, camExec).also { cam = it }
            val surfaces = listOfNotNull(r.surface, p?.surface)
            val outs = (surfaces + listOfNotNull(j?.surface)).map { OutputConfiguration(it) }
            if (physicalId != null) outs.forEach { it.setPhysicalCameraId(physicalId) }
            stage = "create session"
            val t0 = SystemClock.elapsedRealtime()
            val s = camera.createSession(outs, camExec)
            o.put("sessionMs", SystemClock.elapsedRealtime() - t0)
            stage = "repeating request"
            val b = camera.device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)
            surfaces.forEach { b.addTarget(it) }
            b.set(CR.CONTROL_AE_TARGET_FPS_RANGE, c.fpsRange)
            vendor(b)
            val t = ResultTracker()
            s.setRepeatingRequest(b.build(), t, camHandler)
            delay(2000)
            if (j != null) {
                stage = "snapshot"
                o.put("snapshot", videoSnapshot(camera, s, j, surfaces))
            }
            delay(2000)
            stage = "stop"
            try {
                s.stopRepeating()
            } catch (_: Exception) {
            }
            delay(300)
            o.put("rec", r.summary()).put("camFps", r2(t.fps())).put("failures", t.failed.get())
            p?.let { o.put("prev", it.summary()) }
            t.last?.let { o.put("result", resultSummary(it, false)) }
            camera.asyncError?.let { o.put("cameraError", it) }
        } catch (e: TimeoutCancellationException) {
            o.put("error", "$stage: timeout")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", errText(stage, e))
        } finally {
            cam?.close()
            rec?.release()
            prev?.release()
            jpeg?.close()
        }
        val rr = o.optJSONObject("rec")
        val pp = o.optJSONObject("prev")
        val res = o.optJSONObject("result")
        report.line(
            "video ${o.optString("label")}: rec ${rr?.opt("frames")}f ${rr?.opt("fps")}fps ${rr?.opt("kbps")}kbps gap=${rr?.opt("maxGapMs")}ms " +
                "lat=${rr?.opt("avgLatencyMs")}ms | prev ${pp?.opt("frames")}f ${pp?.opt("fps")}fps lat=${pp?.opt("avgLatencyMs")}ms | " +
                "camFps=${o.opt("camFps")} session=${o.opt("sessionMs")}ms snap=${o.opt("snapshot")} exp=${res?.opt("exp")} " +
                "iso=${res?.opt("iso")} frameDur=${res?.opt("frameDur")} fpsRange=${res?.opt("fpsRange")} phys=${res?.opt("activePhysical")} " +
                "err=${o.optString("error").take(300)}",
        )
        return o
    }

    private suspend fun videoSnapshot(cam: Cam, s: CameraCaptureSession, jpeg: ImageReader, others: List<Surface>): JSONObject {
        val o = JSONObject()
        val got = CompletableDeferred<IntArray>()
        jpeg.setOnImageAvailableListener({ r ->
            val img = r.acquireNextImage()
            try {
                got.complete(intArrayOf(img.planes[0].buffer.remaining(), img.width, img.height))
            } finally {
                img.close()
            }
        }, imgHandler)
        val b = cam.device.createCaptureRequest(CameraDevice.TEMPLATE_VIDEO_SNAPSHOT)
        b.addTarget(jpeg.surface)
        others.forEach { b.addTarget(it) }
        val t0 = SystemClock.elapsedRealtime()
        s.capture(b.build(), null, camHandler)
        val res = withTimeoutOrNull(4000) { got.await() }
        o.put("ms", SystemClock.elapsedRealtime() - t0).put("ok", res != null)
        res?.let { o.put("bytes", it[0]).put("w", it[1]).put("h", it[2]) }
        return o
    }

    // ---------------------------------------------------------------- lens switching while recording

    private suspend fun lensSwitchTests() {
        val arr = report.arr("lensSwitch")
        arr.put(lensSwitch(AVC, 1920, 1080, 16_000_000))
        arr.put(lensSwitch(HEVC, 3840, 2160, 40_000_000))
    }

    private suspend fun lensSwitch(mime: String, w: Int, h: Int, bitrate: Int): JSONObject {
        val o = JSONObject().put("label", "lens switch while recording $mime ${w}x$h")
        var cam: Cam? = null
        var rec: EncoderCounter? = null
        var prev: EncoderCounter? = null
        var grabber: FrameGrabber? = null
        var stage = "setup"
        try {
            val active = manager.getCameraCharacteristics("0").get(CC.SENSOR_INFO_ACTIVE_ARRAY_SIZE)!!
            val r = EncoderCounter("rec", mime, w, h, 30, bitrate, encHandler).also { rec = it }
            val p = EncoderCounter("prev", AVC, 1280, 720, 30, 2_500_000, encHandler).also { prev = it }
            val g = FrameGrabber(640, 480, imgHandler).also { grabber = it }
            val camera = manager.openCam("0", camExec).also { cam = it }
            stage = "session rec+prev+yuv"
            var targets = listOf(r.surface, p.surface, g.surface)
            val s = try {
                camera.createSession(targets.map { OutputConfiguration(it) }, camExec)
            } catch (e: CancellationException) {
                throw e
            } catch (e: Exception) {
                o.put("threeStreamError", errText(stage, e))
                stage = "session rec+prev"
                targets = listOf(r.surface, p.surface)
                camera.createSession(targets.map { OutputConfiguration(it) }, camExec)
            }
            val withYuv = targets.size == 3
            o.put("yuvSnapshots", withYuv)
            val phases = listOf<Pair<String, (CR.Builder) -> Unit>>(
                "main" to { _ -> },
                "wide" to { b -> b.set(CR.LENS_FOCAL_LENGTH, 1.78f) },
                "tele" to { b -> b.set(CR.SCALER_CROP_REGION, centerCrop(active, 3f)) },
                "main-again" to { b -> b.set(CR.LENS_FOCAL_LENGTH, 5.58f) },
            )
            val t = ResultTracker()
            val parr = JSONArray()
            for ((name, mod) in phases) {
                stage = "phase $name"
                val b = camera.device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)
                targets.forEach { b.addTarget(it) }
                b.set(CR.CONTROL_AE_TARGET_FPS_RANGE, Range(30, 30))
                b.set(CR.CONTROL_AF_MODE, CM.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                mod(b)
                val startUs = r.lastPts()
                t.reset()
                s.setRepeatingRequest(b.build(), t, camHandler)
                delay(2500)
                val endUs = r.lastPts()
                val po = JSONObject().put("phase", name)
                    .put("recFrames", r.framesBetween(startUs + 1, endUs + 1))
                    .put("camFps", r2(t.fps()))
                    .put("failures", t.failed.get())
                t.last?.let {
                    po.put("activePhysical", it.get(RS.LOGICAL_MULTI_CAMERA_ACTIVE_PHYSICAL_ID) ?: "?")
                        .put("focal", it.get(RS.LENS_FOCAL_LENGTH)?.toDouble() ?: 0.0)
                        .put("exp", it.get(RS.SENSOR_EXPOSURE_TIME) ?: 0L)
                        .put("frameDur", it.get(RS.SENSOR_FRAME_DURATION) ?: 0L)
                }
                if (withYuv) {
                    val f = g.grab()
                    val img = "rec_${w}x${h}_$name.jpg"
                    withContext(Dispatchers.Default) { f.toJpeg(File(dir, img)) }
                    po.put("img", img)
                }
                parr.put(po)
                report.line("lens switch ${w}x$h $name: $po")
            }
            o.put("phases", parr)
            stage = "stop"
            try {
                s.stopRepeating()
            } catch (_: Exception) {
            }
            delay(300)
            o.put("rec", r.summary()).put("prev", p.summary())
        } catch (e: TimeoutCancellationException) {
            o.put("error", "$stage: timeout")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", errText(stage, e))
        } finally {
            cam?.close()
            rec?.release()
            prev?.release()
            grabber?.close()
        }
        report.line("${o.optString("label")}: rec=${o.optJSONObject("rec")} err=${o.optString("error").take(300)}")
        return o
    }

    // ---------------------------------------------------------------- recording on ultra-wide / tele opened directly

    private suspend fun directLensVideoTests() {
        val arr = report.arr("directLensVideo")
        arr.put(runVideoCombo(VideoCombo("wide avc1080+avc720+jpeg1080", AVC, 1920, 1080, 16_000_000, Size(1920, 1080)), cameraId = "4"))
        arr.put(runVideoCombo(VideoCombo("wide hevc2160+avc720 fps[30,30]", HEVC, 3840, 2160, 40_000_000, null), cameraId = "4"))
        arr.put(runVideoCombo(VideoCombo("wide hevc2160+avc720 fps[20,20]", HEVC, 3840, 2160, 40_000_000, null, Range(20, 20)), cameraId = "4"))
        arr.put(runVideoCombo(VideoCombo("tele avc1080+avc720+jpeg1080", AVC, 1920, 1080, 16_000_000, Size(1920, 1080)), cameraId = "6"))
        arr.put(runVideoCombo(VideoCombo("tele hevc2160+avc720 fps[30,30]", HEVC, 3840, 2160, 40_000_000, null), cameraId = "6"))
        arr.put(runVideoCombo(VideoCombo("main hevc2160+avc720+jpeg2160", HEVC, 3840, 2160, 40_000_000, Size(3840, 2160)), cameraId = "2"))
    }

    // ---------------------------------------------------------------- start/stop recording without a new session

    private suspend fun persistentSurfaceTest(): JSONObject {
        val o = JSONObject().put("label", "persistent input surface: two recordings in one camera session")
        val ps = MediaCodec.createPersistentInputSurface()
        var cam: Cam? = null
        var prev: EncoderCounter? = null
        var recA: EncoderCounter? = null
        var recB: EncoderCounter? = null
        var stage = "encoder A"
        try {
            val a = EncoderCounter("recA", AVC, 1920, 1080, 30, 16_000_000, encHandler, ps).also { recA = it }
            val p = EncoderCounter("prev", AVC, 1280, 720, 30, 2_500_000, encHandler).also { prev = it }
            stage = "open"
            val camera = manager.openCam("0", camExec).also { cam = it }
            stage = "session"
            val s = camera.createSession(listOf(OutputConfiguration(ps), OutputConfiguration(p.surface)), camExec)
            val t = ResultTracker()
            fun req(withRec: Boolean): CR {
                val b = camera.device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)
                b.addTarget(p.surface)
                if (withRec) b.addTarget(ps)
                b.set(CR.CONTROL_AE_TARGET_FPS_RANGE, Range(30, 30))
                return b.build()
            }
            stage = "preview only"
            s.setRepeatingRequest(req(false), t, camHandler)
            delay(1500)
            stage = "recording A"
            s.setRepeatingRequest(req(true), t, camHandler)
            delay(2000)
            s.setRepeatingRequest(req(false), t, camHandler)
            delay(300)
            stage = "finish A"
            a.finish()
            o.put("recA", a.summary())
            delay(1000)
            stage = "encoder B"
            val bEnc = EncoderCounter("recB", AVC, 1920, 1080, 30, 16_000_000, encHandler, ps).also { recB = it }
            stage = "recording B"
            s.setRepeatingRequest(req(true), t, camHandler)
            delay(2000)
            s.setRepeatingRequest(req(false), t, camHandler)
            delay(300)
            stage = "finish B"
            bEnc.finish()
            o.put("recB", bEnc.summary())
            o.put("prev", p.summary()).put("failures", t.failed.get()).put("camFps", r2(t.fps()))
            camera.asyncError?.let { o.put("cameraError", it) }
        } catch (e: TimeoutCancellationException) {
            o.put("error", "$stage: timeout")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", errText(stage, e))
        } finally {
            cam?.close()
            prev?.release()
            recA?.release()
            recB?.release()
            ps.release()
        }
        report.line("persistent surface: A=${o.optJSONObject("recA")} B=${o.optJSONObject("recB")} prev=${o.optJSONObject("prev")} err=${o.optString("error").take(300)}")
        return o
    }

    // ---------------------------------------------------------------- manual controls in recording mode

    private suspend fun manualExposureVideoTests() {
        val arr = report.arr("manualExposureVideo")
        val cases = listOf(
            Triple("1/60s iso400", 16_666_667L, 400),
            Triple("1/30s iso200", 33_333_333L, 200),
            Triple("1/25s iso200", 40_000_000L, 200),
            Triple("1/1000s iso1600", 1_000_000L, 1600),
        )
        for ((label, exp, iso) in cases) {
            arr.put(
                runVideoCombo(VideoCombo("manual $label avc1080", AVC, 1920, 1080, 16_000_000, null)) { b ->
                    b.set(CR.CONTROL_AE_MODE, CM.CONTROL_AE_MODE_OFF)
                    b.set(CR.SENSOR_EXPOSURE_TIME, exp)
                    b.set(CR.SENSOR_SENSITIVITY, iso)
                    b.set(CR.SENSOR_FRAME_DURATION, 33_333_333L)
                },
            )
        }
        arr.put(
            runVideoCombo(VideoCombo("manual focus 1m + wb gains avc1080", AVC, 1920, 1080, 16_000_000, null)) { b ->
                b.set(CR.CONTROL_AF_MODE, CM.CONTROL_AF_MODE_OFF)
                b.set(CR.LENS_FOCUS_DISTANCE, 1f)
                b.set(CR.CONTROL_AWB_MODE, CM.CONTROL_AWB_MODE_OFF)
                b.set(CR.COLOR_CORRECTION_MODE, CM.COLOR_CORRECTION_MODE_TRANSFORM_MATRIX)
                b.set(CR.COLOR_CORRECTION_GAINS, RggbChannelVector(2.4f, 1f, 1f, 2.4f))
                b.set(CR.COLOR_CORRECTION_TRANSFORM, identity)
            },
        )
    }

    // ---------------------------------------------------------------- frame rates

    private suspend fun frameRateTests() {
        val arr = report.arr("frameRate")
        for (fps in listOf(24, 25, 30)) {
            arr.put(runVideoCombo(VideoCombo("avc1080 fps[$fps,$fps]", AVC, 1920, 1080, 16_000_000, null, Range(fps, fps))))
        }
        arr.put(runVideoCombo(VideoCombo("hevc2160 fps[24,24]", HEVC, 3840, 2160, 40_000_000, null, Range(24, 24))))
    }

    private suspend fun highSpeedTests() {
        val arr = report.arr("highSpeed")
        val preview = withTimeoutOrNull(3000) { previewSurface.await() }
        if (preview == null) {
            arr.put(JSONObject().put("error", "no preview surface"))
            report.line("highspeed: no preview surface")
            return
        }
        arr.put(highSpeed(1920, 1080, 120, preview))
    }

    private suspend fun highSpeed(w: Int, h: Int, fps: Int, preview: Surface): JSONObject {
        val o = JSONObject().put("label", "highspeed ${w}x$h@$fps (SurfaceView preview + encoder)")
        var cam: Cam? = null
        var rec: EncoderCounter? = null
        var stage = "encoder"
        try {
            val r = EncoderCounter("hs", AVC, w, h, fps, 40_000_000, encHandler).also { rec = it }
            stage = "open"
            val camera = manager.openCam("0", camExec).also { cam = it }
            stage = "session"
            val s = camera.createSession(
                listOf(OutputConfiguration(preview), OutputConfiguration(r.surface)),
                camExec,
                SessionConfiguration.SESSION_HIGH_SPEED,
            ) as CameraConstrainedHighSpeedCaptureSession
            stage = "burst"
            val b = camera.device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)
            b.addTarget(preview)
            b.addTarget(r.surface)
            b.set(CR.CONTROL_AE_TARGET_FPS_RANGE, Range(fps, fps))
            val t = ResultTracker()
            s.setRepeatingBurst(s.createHighSpeedRequestList(b.build()), t, camHandler)
            delay(3000)
            stage = "stop"
            try {
                s.stopRepeating()
            } catch (_: Exception) {
            }
            delay(300)
            o.put("rec", r.summary()).put("camFps", r2(t.fps())).put("failures", t.failed.get())
            camera.asyncError?.let { o.put("cameraError", it) }
        } catch (e: TimeoutCancellationException) {
            o.put("error", "$stage: timeout")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", errText(stage, e))
        } finally {
            cam?.close()
            rec?.release()
        }
        val rr = o.optJSONObject("rec")
        report.line("${o.optString("label")}: rec ${rr?.opt("frames")}f ${rr?.opt("fps")}fps camFps=${o.opt("camFps")} err=${o.optString("error").take(300)}")
        return o
    }

    // ---------------------------------------------------------------- run 3: preview through the GPU

    private data class GlCase(
        val label: String,
        val mime: String,
        val w: Int,
        val h: Int,
        val bitrate: Int,
        val jpeg: Size?,
        val fps: Int = 30,
        val cameraId: String = "0",
    )

    private suspend fun pipelineTests() {
        val diag = report.arr("diag")
        step("diag-single-encoder", 30_000) { diag.put(diagRun("rec1080 only", "none")) }
        step("diag-encoder+yuv", 30_000) { diag.put(diagRun("rec1080 + yuv720 reader", "yuv")) }
        step("diag-prev-encoder-first", 30_000) { diag.put(diagRun("prev720 encoder created first + rec1080", "encoder-first")) }
        val gl = report.arr("gl")
        step("gl-1080", 40_000) { gl.put(glRun(GlCase("rec avc1080 + gl720 + jpeg1080", AVC, 1920, 1080, 16_000_000, Size(1920, 1080)))) }
        step("gl-2160", 40_000) { gl.put(glRun(GlCase("rec hevc2160 + gl720 + jpeg2160", HEVC, 3840, 2160, 40_000_000, Size(3840, 2160)))) }
        step("gl-1080-60", 40_000) { gl.put(glRun(GlCase("rec avc1080@60 + gl720@30 + jpeg1080", AVC, 1920, 1080, 24_000_000, Size(1920, 1080), 60))) }
        step("gl-wide-direct", 40_000) { gl.put(glRun(GlCase("rec avc1080 + gl720", AVC, 1920, 1080, 16_000_000, null, 30, "4"))) }
        step("gl-lens-switch-1080", 60_000) { report.arr("glLensSwitch").put(lensSwitchGl(AVC, 1920, 1080, 16_000_000)) }
        step("gl-lens-switch-2160", 60_000) { report.arr("glLensSwitch").put(lensSwitchGl(HEVC, 3840, 2160, 40_000_000)) }
        step("gl-persistent", 60_000) { report.arr("glPersistent").put(persistentGl()) }
        step("gl-photo-40mp", 60_000) { report.arr("glPhoto").put(photoModesGl(Size(7296, 5472))) }
        step("gl-photo-10mp", 60_000) { report.arr("glPhoto").put(photoModesGl(Size(3648, 2736))) }
        step("gl-highspeed", 60_000) { report.arr("glHighSpeed").put(highSpeedGl()) }
        // May be rejected or hang the HAL: last.
        step("risky-2160-60", 40_000) { gl.put(glRun(GlCase("rec hevc2160@60 + gl720", HEVC, 3840, 2160, 60_000_000, null, 60))) }
    }

    /** Why did two encoder surfaces stall? Compare with one encoder, and encoder + YUV reader. */
    private suspend fun diagRun(label: String, kind: String): JSONObject {
        val o = JSONObject().put("label", label)
        var cam: Cam? = null
        var rec: EncoderCounter? = null
        var prev: EncoderCounter? = null
        var yuv: FrameGrabber? = null
        var stage = "setup"
        try {
            if (kind == "encoder-first") prev = EncoderCounter("prev", AVC, 1280, 720, 30, 2_500_000, encHandler)
            val r = EncoderCounter("rec", AVC, 1920, 1080, 30, 16_000_000, encHandler).also { rec = it }
            if (kind == "yuv") yuv = FrameGrabber(1280, 720, imgHandler)
            val camera = manager.openCam("0", camExec).also { cam = it }
            val streams = listOfNotNull(r.surface, prev?.surface, yuv?.surface)
            stage = "session"
            val s = camera.createSession(streams.map { OutputConfiguration(it) }, camExec)
            val b = camera.device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)
            streams.forEach { b.addTarget(it) }
            b.set(CR.CONTROL_AE_TARGET_FPS_RANGE, Range(30, 30))
            val t = ResultTracker()
            stage = "repeating"
            s.setRepeatingRequest(b.build(), t, camHandler)
            delay(3000)
            try {
                s.stopRepeating()
            } catch (_: Exception) {
            }
            delay(300)
            o.put("rec", r.summary()).put("camResults", t.completed.get()).put("camFps", r2(t.fps()))
            prev?.let { o.put("prev", it.summary()) }
            yuv?.let { o.put("yuvFrames", it.count.get()) }
            camera.asyncError?.let { o.put("cameraError", it) }
        } catch (e: TimeoutCancellationException) {
            o.put("error", "$stage: timeout")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", errText(stage, e))
        } finally {
            cam?.close()
            rec?.release()
            prev?.release()
            yuv?.close()
        }
        report.line(
            "diag $label: rec=${o.optJSONObject("rec")?.opt("frames")} prev=${o.optJSONObject("prev")?.opt("frames")} " +
                "yuv=${o.opt("yuvFrames")} camResults=${o.opt("camResults")} camErr=${o.opt("cameraError")} err=${o.optString("error").take(200)}",
        )
        return o
    }

    /** One JPEG capture; [mod] must repeat the current lens/zoom settings so the capture does not jump lenses. */
    private suspend fun jpegCapture(
        cam: Cam,
        s: CameraCaptureSession,
        jpeg: ImageReader,
        others: List<Surface>,
        template: Int,
        saveAs: String?,
        mod: (CR.Builder) -> Unit = {},
    ): JSONObject {
        val o = JSONObject()
        val got = CompletableDeferred<ByteArray>()
        jpeg.setOnImageAvailableListener({ r ->
            val img = r.acquireNextImage()
            try {
                val buf = img.planes[0].buffer
                val bytes = ByteArray(buf.remaining())
                buf.get(bytes)
                got.complete(bytes)
            } finally {
                img.close()
            }
        }, imgHandler)
        val b = cam.device.createCaptureRequest(template)
        b.addTarget(jpeg.surface)
        others.forEach { b.addTarget(it) }
        b.set(CR.JPEG_QUALITY, 90.toByte())
        mod(b)
        val t0 = SystemClock.elapsedRealtime()
        s.capture(b.build(), null, camHandler)
        val bytes = withTimeoutOrNull(5000) { got.await() }
        o.put("ms", SystemClock.elapsedRealtime() - t0).put("ok", bytes != null)
        if (bytes != null) {
            o.put("bytes", bytes.size)
            if (saveAs != null) {
                File(dir, saveAs).writeBytes(bytes)
                o.put("file", saveAs)
            }
        }
        return o
    }

    private fun relayInfo(g: GlRelay) =
        JSONObject().put("received", g.received.get()).put("drawn", g.drawn.get()).put("error", g.error ?: JSONObject.NULL)

    /** Recording encoder fed directly by the camera; preview goes camera -> SurfaceTexture -> GL -> preview encoder. */
    private suspend fun glRun(c: GlCase): JSONObject {
        val o = JSONObject().put("label", c.label + if (c.cameraId != "0") " @cam${c.cameraId}" else "")
        var cam: Cam? = null
        var rec: EncoderCounter? = null
        var prev: EncoderCounter? = null
        var relay: GlRelay? = null
        var jpeg: ImageReader? = null
        var stage = "rec encoder"
        try {
            val r = EncoderCounter("rec", c.mime, c.w, c.h, c.fps, c.bitrate, encHandler).also { rec = it }
            stage = "preview encoder"
            val p = EncoderCounter("prev", AVC, 1280, 720, 30, 2_500_000, encHandler, monoClock = false).also { prev = it }
            stage = "gl relay"
            val g = GlRelay(1280, 720, p.surface, 1280, 720, 30).also { relay = it }
            val j = c.jpeg?.let { ImageReader.newInstance(it.width, it.height, ImageFormat.JPEG, 2) }.also { jpeg = it }
            stage = "open"
            val camera = manager.openCam(c.cameraId, camExec).also { cam = it }
            val streams = listOf(r.surface, g.inputSurface)
            stage = "session"
            val t0 = SystemClock.elapsedRealtime()
            val s = camera.createSession((streams + listOfNotNull(j?.surface)).map { OutputConfiguration(it) }, camExec)
            o.put("sessionMs", SystemClock.elapsedRealtime() - t0)
            val b = camera.device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)
            streams.forEach { b.addTarget(it) }
            b.set(CR.CONTROL_AE_TARGET_FPS_RANGE, Range(c.fps, c.fps))
            val t = ResultTracker()
            stage = "repeating"
            s.setRepeatingRequest(b.build(), t, camHandler)
            delay(2000)
            if (j != null) {
                stage = "snapshot"
                o.put("snapshot", jpegCapture(camera, s, j, streams, CameraDevice.TEMPLATE_VIDEO_SNAPSHOT, null))
            }
            delay(2000)
            stage = "stop"
            try {
                s.stopRepeating()
            } catch (_: Exception) {
            }
            delay(300)
            o.put("rec", r.summary()).put("prev", p.summary()).put("relay", relayInfo(g))
            o.put("camFps", r2(t.fps())).put("failures", t.failed.get())
            t.last?.let { o.put("result", resultSummary(it, false)) }
            camera.asyncError?.let { o.put("cameraError", it) }
        } catch (e: TimeoutCancellationException) {
            o.put("error", "$stage: timeout")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", errText(stage, e))
        } finally {
            cam?.close()
            relay?.release()
            rec?.release()
            prev?.release()
            jpeg?.close()
        }
        val rr = o.optJSONObject("rec")
        val pp = o.optJSONObject("prev")
        report.line(
            "gl ${o.optString("label")}: rec ${rr?.opt("frames")}f ${rr?.opt("fps")}fps gap=${rr?.opt("maxGapMs")}ms lat=${rr?.opt("avgLatencyMs")}ms " +
                "| prev ${pp?.opt("frames")}f ${pp?.opt("fps")}fps gap=${pp?.opt("maxGapMs")}ms lat=${pp?.opt("avgLatencyMs")}ms | relay=${o.opt("relay")} " +
                "camFps=${o.opt("camFps")} snap=${o.opt("snapshot")} camErr=${o.opt("cameraError")} err=${o.optString("error").take(300)}",
        )
        return o
    }

    private suspend fun lensSwitchGl(mime: String, w: Int, h: Int, bitrate: Int): JSONObject {
        val o = JSONObject().put("label", "GL lens switch while recording $mime ${w}x$h")
        var cam: Cam? = null
        var rec: EncoderCounter? = null
        var prev: EncoderCounter? = null
        var relay: GlRelay? = null
        var jpeg: ImageReader? = null
        var stage = "setup"
        try {
            val active = manager.getCameraCharacteristics("0").get(CC.SENSOR_INFO_ACTIVE_ARRAY_SIZE)!!
            val r = EncoderCounter("rec", mime, w, h, 30, bitrate, encHandler).also { rec = it }
            val p = EncoderCounter("prev", AVC, 1280, 720, 30, 2_500_000, encHandler, monoClock = false).also { prev = it }
            val g = GlRelay(1280, 720, p.surface, 1280, 720, 30).also { relay = it }
            val j = ImageReader.newInstance(w, h, ImageFormat.JPEG, 2).also { jpeg = it }
            val camera = manager.openCam("0", camExec).also { cam = it }
            val streams = listOf(r.surface, g.inputSurface)
            stage = "session"
            val s = camera.createSession((streams + j.surface).map { OutputConfiguration(it) }, camExec)
            val phases = listOf<Pair<String, (CR.Builder) -> Unit>>(
                "main" to { _ -> },
                "wide" to { b -> b.set(CR.LENS_FOCAL_LENGTH, 1.78f) },
                "tele" to { b -> b.set(CR.SCALER_CROP_REGION, centerCrop(active, 3f)) },
                "main-again" to { b -> b.set(CR.LENS_FOCAL_LENGTH, 5.58f) },
            )
            val t = ResultTracker()
            val parr = JSONArray()
            for ((name, mod) in phases) {
                stage = "phase $name"
                val b = camera.device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)
                streams.forEach { b.addTarget(it) }
                b.set(CR.CONTROL_AE_TARGET_FPS_RANGE, Range(30, 30))
                b.set(CR.CONTROL_AF_MODE, CM.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                mod(b)
                val startUs = r.lastPts()
                t.reset()
                s.setRepeatingRequest(b.build(), t, camHandler)
                delay(2500)
                val endUs = r.lastPts()
                val po = JSONObject().put("phase", name)
                    .put("recFrames", r.framesBetween(startUs + 1, endUs + 1))
                    .put("camFps", r2(t.fps()))
                    .put("failures", t.failed.get())
                t.last?.let {
                    po.put("activePhysical", it.get(RS.LOGICAL_MULTI_CAMERA_ACTIVE_PHYSICAL_ID) ?: "?")
                        .put("focal", it.get(RS.LENS_FOCAL_LENGTH)?.toDouble() ?: 0.0)
                }
                stage = "snapshot $name"
                po.put(
                    "snapshot",
                    jpegCapture(camera, s, j, streams, CameraDevice.TEMPLATE_VIDEO_SNAPSHOT, "lens_${w}x${h}_$name.jpg") { sb ->
                        sb.set(CR.CONTROL_AF_MODE, CM.CONTROL_AF_MODE_CONTINUOUS_VIDEO)
                        mod(sb)
                    },
                )
                delay(500)
                parr.put(po)
                report.line("gl lens switch ${w}x$h $name: $po")
            }
            o.put("phases", parr)
            stage = "stop"
            try {
                s.stopRepeating()
            } catch (_: Exception) {
            }
            delay(300)
            o.put("rec", r.summary()).put("prev", p.summary()).put("relay", relayInfo(g))
            camera.asyncError?.let { o.put("cameraError", it) }
        } catch (e: TimeoutCancellationException) {
            o.put("error", "$stage: timeout")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", errText(stage, e))
        } finally {
            cam?.close()
            relay?.release()
            rec?.release()
            prev?.release()
            jpeg?.close()
        }
        report.line("${o.optString("label")}: rec=${o.optJSONObject("rec")} prev=${o.optJSONObject("prev")} err=${o.optString("error").take(300)}")
        return o
    }

    /** Two recordings in one camera session: the recorder uses a persistent input surface. */
    private suspend fun persistentGl(): JSONObject {
        val o = JSONObject().put("label", "GL preview + persistent recording surface, two recordings")
        val ps = MediaCodec.createPersistentInputSurface()
        var cam: Cam? = null
        var prev: EncoderCounter? = null
        var relay: GlRelay? = null
        var recA: EncoderCounter? = null
        var recB: EncoderCounter? = null
        var stage = "encoder A"
        try {
            val a = EncoderCounter("recA", HEVC, 3840, 2160, 30, 40_000_000, encHandler, ps).also { recA = it }
            val p = EncoderCounter("prev", AVC, 1280, 720, 30, 2_500_000, encHandler, monoClock = false).also { prev = it }
            val g = GlRelay(1280, 720, p.surface, 1280, 720, 30).also { relay = it }
            stage = "open"
            val camera = manager.openCam("0", camExec).also { cam = it }
            stage = "session"
            val s = camera.createSession(listOf(OutputConfiguration(ps), OutputConfiguration(g.inputSurface)), camExec)
            val t = ResultTracker()
            fun req(withRec: Boolean): CR {
                val b = camera.device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)
                b.addTarget(g.inputSurface)
                if (withRec) b.addTarget(ps)
                b.set(CR.CONTROL_AE_TARGET_FPS_RANGE, Range(30, 30))
                return b.build()
            }
            stage = "preview only"
            s.setRepeatingRequest(req(false), t, camHandler)
            delay(1500)
            stage = "recording A"
            s.setRepeatingRequest(req(true), t, camHandler)
            delay(2500)
            s.setRepeatingRequest(req(false), t, camHandler)
            delay(200)
            stage = "finish A"
            a.finish()
            o.put("recA", a.summary())
            delay(1000)
            stage = "encoder B"
            val bEnc = EncoderCounter("recB", HEVC, 3840, 2160, 30, 40_000_000, encHandler, ps).also { recB = it }
            stage = "recording B"
            s.setRepeatingRequest(req(true), t, camHandler)
            delay(2500)
            s.setRepeatingRequest(req(false), t, camHandler)
            delay(200)
            stage = "finish B"
            bEnc.finish()
            o.put("recB", bEnc.summary())
            delay(500)
            o.put("prev", p.summary()).put("relay", relayInfo(g)).put("failures", t.failed.get()).put("camFps", r2(t.fps()))
            camera.asyncError?.let { o.put("cameraError", it) }
        } catch (e: TimeoutCancellationException) {
            o.put("error", "$stage: timeout")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", errText(stage, e))
        } finally {
            cam?.close()
            relay?.release()
            prev?.release()
            recA?.release()
            recB?.release()
            ps.release()
        }
        report.line(
            "gl persistent: A=${o.optJSONObject("recA")} B=${o.optJSONObject("recB")} prev=${o.optJSONObject("prev")} " +
                "camErr=${o.opt("cameraError")} err=${o.optString("error").take(300)}",
        )
        return o
    }

    /** One session for photo and video: preview, then a full-size photo, then recording with a snapshot. */
    private suspend fun photoModesGl(jpegSize: Size): JSONObject {
        val o = JSONObject().put("label", "GL preview + hevc2160 rec + jpeg $jpegSize in one session")
        var cam: Cam? = null
        var rec: EncoderCounter? = null
        var prev: EncoderCounter? = null
        var relay: GlRelay? = null
        var jpeg: ImageReader? = null
        var stage = "setup"
        try {
            val r = EncoderCounter("rec", HEVC, 3840, 2160, 30, 40_000_000, encHandler).also { rec = it }
            val p = EncoderCounter("prev", AVC, 1280, 720, 30, 2_500_000, encHandler, monoClock = false).also { prev = it }
            val g = GlRelay(1280, 720, p.surface, 1280, 720, 30).also { relay = it }
            val j = ImageReader.newInstance(jpegSize.width, jpegSize.height, ImageFormat.JPEG, 2).also { jpeg = it }
            val camera = manager.openCam("0", camExec).also { cam = it }
            stage = "session"
            val s = camera.createSession(listOf(r.surface, g.inputSurface, j.surface).map { OutputConfiguration(it) }, camExec)
            val t = ResultTracker()
            val pb = camera.device.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW)
            pb.addTarget(g.inputSurface)
            stage = "preview"
            s.setRepeatingRequest(pb.build(), t, camHandler)
            delay(1500)
            stage = "still capture"
            o.put("still", jpegCapture(camera, s, j, listOf(g.inputSurface), CameraDevice.TEMPLATE_STILL_CAPTURE, null))
            delay(500)
            stage = "recording"
            val rb = camera.device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)
            rb.addTarget(g.inputSurface)
            rb.addTarget(r.surface)
            rb.set(CR.CONTROL_AE_TARGET_FPS_RANGE, Range(30, 30))
            s.setRepeatingRequest(rb.build(), t, camHandler)
            delay(1500)
            stage = "video snapshot"
            o.put("videoSnapshot", jpegCapture(camera, s, j, listOf(g.inputSurface, r.surface), CameraDevice.TEMPLATE_VIDEO_SNAPSHOT, null))
            delay(1500)
            try {
                s.stopRepeating()
            } catch (_: Exception) {
            }
            delay(300)
            o.put("rec", r.summary()).put("prev", p.summary()).put("relay", relayInfo(g)).put("failures", t.failed.get())
            camera.asyncError?.let { o.put("cameraError", it) }
        } catch (e: TimeoutCancellationException) {
            o.put("error", "$stage: timeout")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", errText(stage, e))
        } finally {
            cam?.close()
            relay?.release()
            rec?.release()
            prev?.release()
            jpeg?.close()
        }
        report.line(
            "gl photo $jpegSize: still=${o.opt("still")} snap=${o.opt("videoSnapshot")} rec=${o.optJSONObject("rec")?.opt("frames")}f " +
                "gap=${o.optJSONObject("rec")?.opt("maxGapMs")}ms prev=${o.optJSONObject("prev")?.opt("frames")}f camErr=${o.opt("cameraError")} " +
                "err=${o.optString("error").take(300)}",
        )
        return o
    }

    /** 1080p120 with the GL relay as the preview stream (drawn at most 30 times per second). */
    private suspend fun highSpeedGl(): JSONObject {
        val o = JSONObject().put("label", "highspeed 1920x1080@120 + GL preview 720p@30")
        var cam: Cam? = null
        var rec: EncoderCounter? = null
        var prev: EncoderCounter? = null
        var relay: GlRelay? = null
        var stage = "setup"
        try {
            val r = EncoderCounter("hs", AVC, 1920, 1080, 120, 40_000_000, encHandler).also { rec = it }
            val p = EncoderCounter("prev", AVC, 1280, 720, 30, 2_500_000, encHandler, monoClock = false).also { prev = it }
            val g = GlRelay(1920, 1080, p.surface, 1280, 720, 30).also { relay = it }
            val camera = manager.openCam("0", camExec).also { cam = it }
            stage = "session"
            val s = camera.createSession(
                listOf(OutputConfiguration(g.inputSurface), OutputConfiguration(r.surface)),
                camExec,
                SessionConfiguration.SESSION_HIGH_SPEED,
            ) as CameraConstrainedHighSpeedCaptureSession
            val b = camera.device.createCaptureRequest(CameraDevice.TEMPLATE_RECORD)
            b.addTarget(g.inputSurface)
            b.addTarget(r.surface)
            b.set(CR.CONTROL_AE_TARGET_FPS_RANGE, Range(120, 120))
            val t = ResultTracker()
            stage = "burst"
            s.setRepeatingBurst(s.createHighSpeedRequestList(b.build()), t, camHandler)
            delay(3000)
            try {
                s.stopRepeating()
            } catch (_: Exception) {
            }
            delay(300)
            o.put("rec", r.summary()).put("prev", p.summary()).put("relay", relayInfo(g)).put("camFps", r2(t.fps()))
            camera.asyncError?.let { o.put("cameraError", it) }
        } catch (e: TimeoutCancellationException) {
            o.put("error", "$stage: timeout")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", errText(stage, e))
        } finally {
            cam?.close()
            relay?.release()
            rec?.release()
            prev?.release()
        }
        report.line(
            "gl highspeed: rec=${o.optJSONObject("rec")?.opt("frames")}f ${o.optJSONObject("rec")?.opt("fps")}fps " +
                "prev=${o.optJSONObject("prev")?.opt("frames")}f relay=${o.opt("relay")} err=${o.optString("error").take(300)}",
        )
        return o
    }

    // ---------------------------------------------------------------- photos

    private suspend fun photoTests() {
        val arr = report.arr("photo")
        for (size in listOf(Size(3648, 2736), Size(7296, 5472))) arr.put(photo(size))
    }

    private suspend fun photo(size: Size): JSONObject {
        val o = JSONObject().put("size", size.toString())
        var cam: Cam? = null
        val grabber = FrameGrabber(640, 480, imgHandler)
        val jpeg = ImageReader.newInstance(size.width, size.height, ImageFormat.JPEG, 2)
        try {
            cam = manager.openCam("0", camExec)
            val s = cam.createSession(listOf(OutputConfiguration(grabber.surface), OutputConfiguration(jpeg.surface)), camExec)
            val pb = cam.device.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW)
            pb.addTarget(grabber.surface)
            s.setRepeatingRequest(pb.build(), null, camHandler)
            delay(1500)
            val got = CompletableDeferred<IntArray>()
            jpeg.setOnImageAvailableListener({ r ->
                val img = r.acquireNextImage()
                try {
                    got.complete(intArrayOf(img.planes[0].buffer.remaining(), img.width, img.height))
                } finally {
                    img.close()
                }
            }, imgHandler)
            val cb = cam.device.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE)
            cb.addTarget(jpeg.surface)
            cb.addTarget(grabber.surface)
            cb.set(CR.JPEG_QUALITY, 95.toByte())
            val t0 = SystemClock.elapsedRealtime()
            s.capture(cb.build(), null, camHandler)
            val r = withTimeoutOrNull(8000) { got.await() }
            o.put("ms", SystemClock.elapsedRealtime() - t0).put("ok", r != null)
            r?.let { o.put("bytes", it[0]).put("w", it[1]).put("h", it[2]) }
        } catch (e: TimeoutCancellationException) {
            o.put("error", "timeout")
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            o.put("error", e.toString())
        } finally {
            cam?.close()
            grabber.close()
            jpeg.close()
        }
        report.line("photo $size: $o")
        return o
    }

    // ---------------------------------------------------------------- audio

    @SuppressLint("MissingPermission")
    private fun audioTests() {
        val arr = report.arr("audio")
        val combos = listOf(
            Triple("camcorder-mono", MediaRecorder.AudioSource.CAMCORDER, AudioFormat.CHANNEL_IN_MONO),
            Triple("camcorder-stereo", MediaRecorder.AudioSource.CAMCORDER, AudioFormat.CHANNEL_IN_STEREO),
            Triple("mic-mono", MediaRecorder.AudioSource.MIC, AudioFormat.CHANNEL_IN_MONO),
            Triple("unprocessed-mono", MediaRecorder.AudioSource.UNPROCESSED, AudioFormat.CHANNEL_IN_MONO),
        )
        for ((label, src, ch) in combos) {
            val o = JSONObject().put("label", label)
            var ar: AudioRecord? = null
            try {
                val channels = if (ch == AudioFormat.CHANNEL_IN_STEREO) 2 else 1
                val min = AudioRecord.getMinBufferSize(48000, ch, AudioFormat.ENCODING_PCM_16BIT)
                ar = AudioRecord(src, 48000, ch, AudioFormat.ENCODING_PCM_16BIT, max(min, 48000 * 2 * channels / 5))
                o.put("state", ar.state).put("minBuf", min)
                if (ar.state == AudioRecord.STATE_INITIALIZED) {
                    ar.startRecording()
                    val buf = ShortArray(48000 * channels)
                    var read = 0
                    val t0 = SystemClock.elapsedRealtime()
                    while (read < buf.size && SystemClock.elapsedRealtime() - t0 < 3000) {
                        val n = ar.read(buf, read, buf.size - read)
                        if (n <= 0) break
                        read += n
                    }
                    val ts = AudioTimestamp()
                    val tsOk = ar.getTimestamp(ts, AudioTimestamp.TIMEBASE_MONOTONIC) == AudioRecord.SUCCESS
                    o.put("read", read).put("timestampOk", tsOk).put("rate", ar.sampleRate).put("channels", ar.channelCount)
                    for (c in 0 until channels) {
                        var s = 0.0
                        var n = 0
                        var i = c
                        while (i < read) {
                            s += buf[i].toDouble() * buf[i]
                            n++
                            i += channels
                        }
                        val rms = sqrt(s / max(n, 1))
                        o.put("dbfs$c", r2(20 * log10(max(rms, 1.0) / 32768.0)))
                    }
                    ar.stop()
                }
            } catch (e: Exception) {
                o.put("error", e.toString())
            } finally {
                ar?.release()
            }
            arr.put(o)
            report.line("audio $label: $o")
        }
    }

    private fun r2(x: Double) = if (x.isFinite()) Math.round(x * 100) / 100.0 else 0.0
    private fun r3(x: Double) = if (x.isFinite()) Math.round(x * 1000) / 1000.0 else 0.0
}
