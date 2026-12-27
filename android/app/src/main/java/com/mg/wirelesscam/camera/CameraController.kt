package com.mg.wirelesscam.camera

import android.content.Context
import android.graphics.ImageFormat
import android.graphics.Rect
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraConstrainedHighSpeedCaptureSession
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.CameraMetadata
import android.hardware.camera2.CaptureRequest
import android.hardware.camera2.CaptureResult
import android.hardware.camera2.TotalCaptureResult
import android.hardware.camera2.params.ColorSpaceTransform
import android.hardware.camera2.params.MeteringRectangle
import android.hardware.camera2.params.OutputConfiguration
import android.hardware.camera2.params.RggbChannelVector
import android.hardware.camera2.params.SessionConfiguration
import android.media.ExifInterface
import android.media.ImageReader
import android.media.MediaFormat
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import android.util.Range
import android.view.Surface
import com.mg.wirelesscam.core.AppLog
import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.core.FrameRatio
import com.mg.wirelesscam.core.Capabilities
import com.mg.wirelesscam.core.Prefs
import com.mg.wirelesscam.media.GlRelay
import com.mg.wirelesscam.media.previewFpsLimit
import com.mg.wirelesscam.media.MediaNames
import com.mg.wirelesscam.media.PreviewEncoder
import com.mg.wirelesscam.media.PreviewPacket
import com.mg.wirelesscam.media.Recorder
import com.mg.wirelesscam.media.CaptureFraming
import com.mg.wirelesscam.media.VideoGeometry
import com.mg.wirelesscam.media.PhotoFraming
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.android.asCoroutineDispatcher
import kotlinx.coroutines.cancel
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import kotlin.math.max
import kotlin.math.min

/**
 * Owns the back camera and the whole capture pipeline:
 *
 * ```
 * camera ─► recording encoder (direct)            [video mode]
 *        ├► SurfaceTexture ─► GL ─► preview encoder ─► computer
 *        └► JPEG                                   [photo mode, or video mode up to 30 fps]
 * ```
 *
 * With mirror, forced framing or video beauty enabled, the encoder cannot take the picture
 * straight from the camera; one selected camera stream goes through GL into both
 * encoders:
 *
 * ```
 * camera ─► SurfaceTexture ─► GL (mirrored) ─► recording encoder
 *        │                                 └► preview encoder ─► computer
 *        └► JPEG                           (native or re-framed JPEG)
 * ```
 *
 * All camera work runs on one thread; public methods only queue work there.
 */
class CameraController(
    ctx: Context,
    private val prefs: Prefs,
    private val mediaDir: File,
    private val events: Events,
) {
    interface Events {
        fun onSettings(settings: CamSettings)
        fun onStatus(status: JSONObject)
        fun onPreviewFormat(width: Int, height: Int, rotation: Int)
        fun onPreviewPacket(packet: PreviewPacket)
        fun onPhoto(info: JSONObject)
        fun onRecordStarted(info: JSONObject)
        fun onRecordFinished(info: JSONObject)
        fun onError(code: String, message: String)
        fun onCameraText(text: String)
    }

    private class WbCal(val points: List<WbMath.Point>, val transforms: List<IntArray>)

    private val assets = ctx.applicationContext.assets
    private val manager = ctx.getSystemService(CameraManager::class.java)
    private val thread = HandlerThread("camera").apply { start() }
    private val handler = Handler(thread.looper)
    private val scope = CoroutineScope(SupervisorJob() + handler.asCoroutineDispatcher())
    private val mutex = Mutex()

    val info: CameraInfo = CapsBuilder.build(manager)
    val caps: Capabilities get() = info.caps

    @Volatile
    var settings: CamSettings = info.caps.sanitize(prefs.loadSettings())
        private set

    /** Raw value from OrientationEventListener, updated by the service. */
    @Volatile
    var deviceOrientation = 0

    private var cam: OpenedCamera? = null
    private var session: CameraCaptureSession? = null
    private var highSpeed = false
    private var relay: GlRelay? = null

    /** The recording encoder fed through GL (framing, flip or beauty), or null on the direct path. */
    private var recordTarget: GlRelay.Target? = null
    private var preview: PreviewEncoder? = null
    @Volatile private var recorder: Recorder? = null
    private var jpeg: ImageReader? = null
    private var builtKey: String? = null
    private var builtGeometry: VideoGeometry? = null
    private var checkingOrientation = false
    private val rejectedInputs = mutableSetOf<Triple<Int, Int, Int>>()
    private val avc by lazy { CapsBuilder.hardwareEncoder(MediaFormat.MIMETYPE_VIDEO_AVC) }
    private val hevc by lazy { CapsBuilder.hardwareEncoder(MediaFormat.MIMETYPE_VIDEO_HEVC) }
    private var previewW = 1280
    private var previewH = 720
    private var inputW = 1280
    private var inputH = 720
    private var tapRegion: MeteringRectangle? = null
    private var photoBusy = false
    private var eisPaused = false
    private var eisHoldUntilMs = 0L
    private var wbCal: WbCal? = loadWbCal()
    private var wbCalibrating = false
    private var reopenAttempts = 0
    private var shuttingDown = false
    private var idle = false

    @Volatile
    private var lastResult: TotalCaptureResult? = null
    private var lastStatusMs = 0L
    private val frameTimes = ArrayDeque<Long>()

    // ------------------------------------------------------------------ public API (thread-safe)

    fun start() {
        scope.launch {
            mutex.withLock { rebuildSafely() }
        }
    }

    /** Applies a partial settings object from the computer. */
    fun updateSettings(partial: JSONObject, zoomStep: Int = 0) {
        scope.launch {
            mutex.withLock {
                val previous = settings
                // Resolve nudges here, after earlier taps have applied. The UI
                // refresh cadence must not coalesce rapid 0.01x button presses.
                if (zoomStep != 0) partial.put("zoom", previous.zoom + zoomStep * .01)
                val next = try {
                    caps.sanitize(previous.merge(partial))
                } catch (_: org.json.JSONException) {
                    events.onError("setting", "拍摄参数有误")
                    events.onSettings(previous)
                    return@withLock
                }
                val rebuild = next.pipelineKey() != builtKey || geometryChanged(next, framing(next))
                val framingChanged = next.frameMode != settings.frameMode || next.frameFit != settings.frameFit ||
                    next.frameRatio != settings.frameRatio ||
                    next.rotation != settings.rotation || next.flip != settings.flip
                if ((rebuild || framingChanged || next.stabilization != settings.stabilization) && recorder?.isBusy == true) {
                    events.onError("busy", "请先停止录像再修改画幅、方向、格式、翻转、防抖或美颜开关。")
                    events.onSettings(settings)
                    return@withLock
                }
                val focusChanged = next.focusMode != settings.focusMode
                // Switching to or from the ultra-wide lens while electronic stabilization runs (or
                // toggling it on the ultra-wide) made this phone's camera crash. So stabilization
                // is turned off first, the lens is switched, and it comes back a moment later.
                val lensChange = !rebuild && isWideZoom(settings.zoom) != isWideZoom(next.zoom)
                if (lensChange && eisActive(still = false)) {
                    eisHoldUntilMs = SystemClock.elapsedRealtime() + EIS_HOLD_MS
                    applyRequest()
                    delay(300)
                }
                settings = next
                prefs.saveSettings(next)
                if (framingChanged || (focusChanged && next.focusMode != CamSettings.FOCUS_AUTO)) tapRegion = null
                // Choosing the output shape on the phone must not wake a sleeping camera.
                if (session == null && cam == null && builtKey == null && !shuttingDown && idle) {
                    events.onSettings(next)
                    return@withLock
                }
                if (lensChange) {
                    tapRegion = null
                    eisHoldUntilMs = SystemClock.elapsedRealtime() + EIS_HOLD_MS
                    scope.launch {
                        delay(EIS_HOLD_MS + 50)
                        mutex.withLock { applyRequest() }
                    }
                }
                if (rebuild) {
                    rebuildSafely(previous)
                } else {
                    // Strength changes update uniforms at the next sensor frame. They
                    // must not restart the repeating request or the recording clock.
                    relay?.beauty = next.takeIf { it.beautyActive && recordTarget != null }
                    if (partial.keys().asSequence().any { !it.startsWith("beauty") }) applyRequest()
                }
                if (!rebuild && framingChanged) {
                    updateFraming()
                }
                events.onSettings(settings)
                if (next.wbMode == CamSettings.WB_MANUAL && wbCal == null && info.supportsManualPostProcessing) calibrateWb()
            }
        }
    }

    /**
     * Tap to focus and meter at ([nx], [ny]), fractions of the preview image as sent (not rotated;
     * mirrored when "flip" is on).
     */
    fun tapFocus(nx: Double, ny: Double) {
        scope.launch {
            mutex.withLock {
                if (session == null || isWide()) return@withLock
                // Back to the picture as the sensor sees it.
                val plan = relay?.framing ?: framing()
                val (x, y) = plan.projection(inputW, inputH, previewW, previewH).sensor(nx, ny) ?: return@withLock
                val vis = ZoomMath.visibleArea(currentCrop(), inputW, inputH)
                val r = ZoomMath.meteringRect(vis, x, y, 0.06, info.activeW, info.activeH)
                AppLog.i(
                    TAG,
                    "tap focus %.3f,%.3f -> %d,%d-%d,%d of %dx%d".format(nx, ny, r[0], r[1], r[2], r[3], info.activeW, info.activeH),
                )
                tapRegion = MeteringRectangle(Rect(r[0], r[1], r[2], r[3]), MeteringRectangle.METERING_WEIGHT_MAX)
                if (settings.focusMode != CamSettings.FOCUS_MANUAL && info.maxAfRegions > 0) {
                    if (settings.focusMode != CamSettings.FOCUS_AUTO) {
                        settings = settings.copy(focusMode = CamSettings.FOCUS_AUTO)
                        events.onSettings(settings)
                    }
                    applyRequest()
                    sendTrigger(CaptureRequest.CONTROL_AF_TRIGGER, CameraMetadata.CONTROL_AF_TRIGGER_START)
                } else {
                    applyRequest()
                }
            }
        }
    }

    /** Back to continuous autofocus and whole-frame metering. */
    fun resetFocus() {
        scope.launch {
            mutex.withLock {
                tapRegion = null
                sendTrigger(CaptureRequest.CONTROL_AF_TRIGGER, CameraMetadata.CONTROL_AF_TRIGGER_CANCEL)
                if (settings.focusMode == CamSettings.FOCUS_AUTO) {
                    settings = settings.copy(focusMode = CamSettings.FOCUS_CONTINUOUS)
                    events.onSettings(settings)
                }
                applyRequest()
            }
        }
    }

    fun takePhoto() {
        scope.launch { mutex.withLock { takePhotoLocked() } }
    }

    fun startRecording() {
        scope.launch {
            mutex.withLock {
                // A tap may arrive before the debounced orientation callback.
                // Re-evaluate after any suspend point, before unlocking the encoder.
                if (recorder?.isBusy == false && geometryChanged(settings, framing())) {
                    val requested = settings
                    rebuildSafely(requested)
                    if (requested != settings) return@withLock
                }
                val r = recorder
                if (r == null) {
                    events.onError("mode", "拍照模式不能录像，请先切换到录像模式")
                    return@withLock
                }
                if (r.isBusy) {
                    events.onError("busy", "上一段录像仍在进行或正在保存，请稍后再试")
                    return@withLock
                }
                val free = mediaDir.usableSpace
                if (free < MIN_FREE_BYTES) {
                    events.onError("storage", "手机剩余空间不足 ${MIN_FREE_BYTES / 1_000_000} MB，不能开始录像")
                    return@withLock
                }
                val plan = framing()
                if (geometryChanged(settings, plan)) {
                    events.onError("format", "正在调整取景尺寸，请待手机方向稳定后再录制")
                    return@withLock
                }
                try {
                    // Snapshot gravity, crop and mirroring before enabling the first frame.
                    updateFraming(plan)
                    recordTarget?.enabled = true
                    r.start(plan)
                } catch (e: Exception) {
                    recordTarget?.enabled = false
                    AppLog.e(TAG, "start recording", e)
                    events.onError("record", "开始录像失败：${e.message}")
                    return@withLock
                }
            }
        }
    }

    fun stopRecording() {
        scope.launch { mutex.withLock { recorder?.requestStop() } }
    }

    /** Closes the camera to save power (no computer connected). Does nothing while recording. */
    fun pauseCamera() {
        scope.launch {
            mutex.withLock {
                if (session == null || recorder?.isBusy == true) return@withLock
                idle = true
                AppLog.i(TAG, "idle: closing the camera")
                teardown(closeCamera = true)
                events.onCameraText("待机中（电脑连接后自动打开相机）")
            }
        }
    }

    /** Reopens the camera after [pauseCamera]. */
    fun resumeCamera() {
        scope.launch {
            mutex.withLock {
                idle = false
                if (session == null && !shuttingDown) {
                    reopenAttempts = 0
                    rebuildSafely()
                }
            }
        }
    }

    fun requestKeyframe() {
        preview?.requestKeyFrame()
    }

    val isRecording: Boolean get() = recorder?.isBusy == true

    fun recordingFileName(): String? = recorder?.currentFileName

    fun previewFormat(): IntArray = intArrayOf(previewW, previewH, rotationDegrees())

    /** Stops everything; finishes a running recording first (up to a few seconds). */
    fun shutdown() {
        runBlocking {
            withTimeoutOrNull(8000) {
                scope.launch {
                    mutex.withLock {
                        shuttingDown = true
                        recorder?.let { r ->
                            if (r.isBusy) {
                                r.requestStop()
                                withContext(Dispatchers.IO) { r.awaitIdle(6000) }
                            }
                        }
                        teardown(closeCamera = true)
                    }
                }.join()
            }
        }
        scope.cancel()
        thread.quitSafely()
    }

    // ------------------------------------------------------------------ pipeline

    private suspend fun rebuildSafely(previous: CamSettings? = null) {
        try {
            try {
                buildSession()
            } catch (e: Exception) {
                when {
                    settings.frameMode != CamSettings.FRAME_AUTO || previous?.frameRatio?.let { it != settings.frameRatio } == true -> {
                        // Some hardware encoders reject particular cropped sizes.
                        // Restore the actual previous preset, preserving skin tuning.
                        AppLog.e(TAG, "capture format rejected", e)
                        settings = previous ?: settings.copy(frameMode = CamSettings.FRAME_AUTO,
                            frameRatio = FrameRatio.NATIVE, rotation = CamSettings.ROTATION_AUTO)
                        events.onError("format", "当前格式不支持所选比例，已恢复之前的画幅。请尝试降低分辨率或帧率。")
                    }
                    settings.beautyActive -> {
                        AppLog.e(TAG, "video beauty setup failed", e)
                        settings = settings.copy(beautyEnabled = false)
                        events.onError("beauty", "当前设备无法启用视频美颜，已恢复原画。")
                    }
                    else -> throw e
                }
                prefs.saveSettings(settings)
                events.onSettings(settings)
                buildSession()
            }
            reopenAttempts = 0
        } catch (e: Exception) {
            AppLog.e(TAG, "rebuild failed", e)
            events.onError("camera", "相机启动失败：${e.message}")
            events.onCameraText("相机启动失败：${e.message}")
            teardown(closeCamera = true)
            scheduleReopen()
        }
    }

    private fun geometry(s: CamSettings, plan: CaptureFraming): VideoGeometry {
        val streams = when {
            rejectedInputs.isEmpty() -> info.videoStreams
            rejectedInputs.count { it.third == s.fps } >= 3 -> emptyList()
            else -> info.videoStreams.filterNot { Triple(it.width, it.height, s.fps) in rejectedInputs }
        }
        return VideoGeometry.choose(s, plan, streams) { w, h ->
            val encoder = if (s.codec == CamSettings.CODEC_HEVC) hevc else avc
            encoder?.areSizeAndRateSupported(w, h, s.fps.toDouble()) != false
        }
    }

    private fun geometryChanged(s: CamSettings, plan: CaptureFraming): Boolean =
        s.mode == CamSettings.MODE_VIDEO && s.frameMode != CamSettings.FRAME_AUTO &&
            runCatching { geometry(s, plan) != builtGeometry }.getOrDefault(true)

    private fun checkOrientation() {
        if (checkingOrientation || mutex.isLocked || idle || shuttingDown || recorder?.isBusy != false ||
            !geometryChanged(settings, framing())) return
        checkingOrientation = true
        scope.launch {
            try {
                delay(350)
                mutex.withLock {
                    if (!idle && !shuttingDown && session != null && recorder?.isBusy == false &&
                        geometryChanged(settings, framing())) rebuildSafely(settings)
                }
            } finally { checkingOrientation = false }
        }
    }

    private suspend fun buildSession() {
        // Camera2 may list a PRIVATE size but refuse it together with a JPEG
        // surface. Retry smaller candidates with their own no-upscale limit.
        while (true) {
            val s = settings
            val shape = geometry(s, framing())
            try {
                rebuild(shape)
                return
            } catch (e: Exception) {
                val key = Triple(shape.inputW, shape.inputH, s.fps)
                if ((shape.inputW == s.videoWidth && shape.inputH == s.videoHeight) ||
                    !rejectedInputs.add(key) || shuttingDown || cam?.lost == true) throw e
                AppLog.w(TAG, "camera input rejected: $key", e)
            }
        }
    }

    private suspend fun rebuild(shape: VideoGeometry) {
        val s = settings
        events.onCameraText("正在启动相机…")
        val photoMode = s.mode == CamSettings.MODE_PHOTO
        val hs = s.isHighSpeed
        // Some cameras advertise a 4:3 JPEG but no 960x720 preview stream.
        val ratio43 = if (photoMode) s.photoWidth * 3 == s.photoHeight * 4 else s.videoWidth * 3 == s.videoHeight * 4
        val size = if (ratio43) info.preview43 else info.preview169
        val (pw, ph) = FrameRatio.coded(s.frameRatio, size.width, size.height)
        val videoW = shape.width
        val videoH = shape.height
        val dbg = debugFlags
        val glRecord = s.glRecording && "noRecorder" !in dbg

        var newPreview: PreviewEncoder? = null
        var newRelay: GlRelay? = null
        var newRecorder: Recorder? = null
        var newJpeg: ImageReader? = null
        try {
            val pe = PreviewEncoder(pw, ph, if (pw == 960) 2_000_000 else 2_500_000, "plainPreview" !in dbg) { p -> events.onPreviewPacket(p) }
            newPreview = pe
            if (!photoMode && "noRecorder" !in dbg) {
                val mime = if (s.codec == CamSettings.CODEC_HEVC) MediaFormat.MIMETYPE_VIDEO_HEVC else MediaFormat.MIMETYPE_VIDEO_AVC
                newRecorder = Recorder(
                    Recorder.VideoSpec(mime, s.codec, videoW, videoH, s.fps, s.effectiveBitrate, shape),
                    mediaDir,
                    recorderListener,
                    tuned = "plainRecorder" !in dbg,
                )
            }
            val previewLimit = previewFpsLimit(if (photoMode) null else s.fps)
            val newPreviewTarget = GlRelay.Target(pe.inputSurface, pw, ph, maxFps = previewLimit)
            var newRecordTarget: GlRelay.Target? = null
            newRelay = if (glRecord && newRecorder != null) {
                // One camera stream at the selected input size feeds both encoders; the recording gets
                // every frame (only while recording), the preview nominally 30 a second.
                val rt = GlRelay.Target(newRecorder.inputSurface, videoW, videoH, maxFps = 0, monotonic = true, enabled = false)
                newRecordTarget = rt
                GlRelay(shape.inputW, shape.inputH, listOf(rt, newPreviewTarget),
                    s.takeIf { it.beautyActive }, faceAssets = assets)
            } else {
                // In 120 fps mode every surface must have the recording size; the relay draws at most 30 fps.
                GlRelay(if (hs) s.videoWidth else size.width, if (hs) s.videoHeight else size.height, listOf(newPreviewTarget))
            }
            val use43 = shape.inputW * 3 <= shape.inputH * 4
            val jpegSize = when {
                "noJpeg" in dbg -> null
                photoMode -> intArrayOf(s.photoWidth, s.photoHeight)
                "jpegVideoSize" in dbg -> intArrayOf(s.videoWidth, s.videoHeight)
                s.fps <= 30 -> (if (use43) info.snapshot43 ?: info.snapshotSize
                    else info.snapshotSize)?.let { intArrayOf(it.width, it.height) }
                else -> null // 60/120 fps: a photo request stalls the recording on this phone
            }
            newJpeg = jpegSize?.let { ImageReader.newInstance(it[0], it[1], ImageFormat.JPEG, 2) }

            val c = cam?.takeIf { !it.lost } ?: manager.openCameraDevice(info.cameraId, handler) { why -> onCameraLost(why) }
                .also { cam = it }
            try {
                session?.stopRepeating()
            } catch (_: Exception) {
            }
            // Order matters on this phone: with the recording stream first (as in the step 1 probe)
            // the camera keeps its frame rate; with the preview stream first and electronic
            // stabilization off it dropped to about 5 fps.
            val outputs = ArrayList<OutputConfiguration>()
            if (newRecordTarget == null) newRecorder?.let { outputs += OutputConfiguration(it.inputSurface) }
            outputs += OutputConfiguration(newRelay.inputSurface)
            newJpeg?.let { outputs += OutputConfiguration(it.surface) }
            val t0 = SystemClock.elapsedRealtime()
            val newSession = c.device.newSession(
                outputs,
                handler,
                if (hs) SessionConfiguration.SESSION_HIGH_SPEED else SessionConfiguration.SESSION_REGULAR,
            )
            AppLog.i(TAG, "session ready in ${SystemClock.elapsedRealtime() - t0} ms: ${s.pipelineKey()}")
            // The new session replaced the old one; now the old parts can go.
            releaseParts()
            session = newSession
            resultCallback = newResultCallback()
            lastResult = null
            highSpeed = hs
            relay = newRelay
            recordTarget = newRecordTarget
            preview = newPreview
            recorder = newRecorder
            jpeg = newJpeg
            previewW = pw
            previewH = ph
            inputW = if (glRecord || hs) shape.inputW else size.width
            inputH = if (glRecord || hs) shape.inputH else size.height
            builtGeometry = shape.takeUnless { photoMode }
            frameTimes.clear()
            builtKey = s.pipelineKey()
            tapRegion = null
            newPreview = null
            newRelay = null
            newRecorder = null
            newJpeg = null
        } finally {
            // Only non-null if something above failed.
            newRelay?.release()
            newPreview?.release()
            newRecorder?.release()
            newJpeg?.close()
        }
        updateFraming(notify = false)
        events.onPreviewFormat(previewW, previewH, rotationDegrees())
        applyRequest()
        preview?.requestKeyFrame()
        events.onCameraText(describe(settings))
    }

    private fun releaseParts() {
        relay?.release()
        relay = null
        recordTarget = null
        preview?.release()
        preview = null
        recorder?.release()
        recorder = null
        jpeg?.close()
        jpeg = null
    }

    private suspend fun teardown(closeCamera: Boolean) {
        try {
            session?.stopRepeating()
        } catch (_: Exception) {
        }
        try {
            session?.close()
        } catch (_: Exception) {
        }
        session = null
        if (closeCamera) {
            cam?.close()
            cam = null
        }
        releaseParts()
        builtKey = null
        builtGeometry = null
    }

    private fun onCameraLost(why: String) {
        AppLog.w(TAG, "camera lost: $why")
        scope.launch {
            mutex.withLock {
                if (shuttingDown) return@withLock
                events.onError("camera_lost", "$why，正在重新连接相机")
                events.onCameraText("相机断开，正在重连…")
                recorder?.requestStop()
                teardown(closeCamera = true)
                scheduleReopen()
            }
        }
    }

    private fun scheduleReopen() {
        if (shuttingDown || reopenAttempts >= 5) return
        reopenAttempts++
        val wait = 1500L * reopenAttempts
        scope.launch {
            delay(wait)
            mutex.withLock {
                if (session == null && !shuttingDown) rebuildSafely()
            }
        }
    }

    // ------------------------------------------------------------------ requests

    private fun isWideZoom(zoom: Double): Boolean = caps.wideZoom != null && info.wideFocal != null && !highSpeed && zoom < 0.999

    private fun isWide(): Boolean = isWideZoom(settings.zoom)

    /**
     * Electronic stabilization is used only on the main and telephoto lenses, up to 30 fps
     * (at 4K 60 fps it cost a quarter of the frames), and never in photo requests.
     */
    private fun eisActive(still: Boolean): Boolean {
        val s = settings
        return s.mode == CamSettings.MODE_VIDEO && s.stabilization && caps.hasStabilization && !still &&
            !eisPaused && !isWide() && !highSpeed && s.fps <= 30 && SystemClock.elapsedRealtime() >= eisHoldUntilMs
    }

    /** The crop (main-lens active-array coordinates) currently requested. */
    private fun currentCrop(): IntArray = ZoomMath.crop(info.activeW, info.activeH, max(1.0, settings.zoom))

    private fun newRequest(template: Int, withRecording: Boolean, still: Boolean): CaptureRequest.Builder {
        val c = cam ?: throw CameraException("相机未打开")
        val b = c.device.createCaptureRequest(template)
        relay?.let { b.addTarget(it.inputSurface) }
        if (withRecording && recordTarget == null) recorder?.let { b.addTarget(it.inputSurface) }
        fillControls(b, still)
        return b
    }

    private fun repeatingTemplate() =
        if (settings.mode == CamSettings.MODE_VIDEO) CameraDevice.TEMPLATE_RECORD else CameraDevice.TEMPLATE_PREVIEW

    private fun applyRequest() {
        val s = session ?: return
        try {
            val b = newRequest(repeatingTemplate(), true, still = false)
            if (highSpeed) {
                val hs = s as CameraConstrainedHighSpeedCaptureSession
                hs.setRepeatingBurst(hs.createHighSpeedRequestList(b.build()), resultCallback, handler)
            } else {
                s.setRepeatingRequest(b.build(), resultCallback, handler)
            }
        } catch (e: Exception) {
            AppLog.e(TAG, "applyRequest", e)
            events.onError("camera", "设置相机参数失败：${e.message}")
        }
    }

    /** One-off capture carrying the current settings plus [key] = [value] (AF/AE triggers). */
    private fun sendTrigger(key: CaptureRequest.Key<Int>, value: Int) {
        val s = session ?: return
        try {
            val b = newRequest(repeatingTemplate(), true, still = false)
            b.set(key, value)
            if (highSpeed) {
                val hs = s as CameraConstrainedHighSpeedCaptureSession
                hs.captureBurst(hs.createHighSpeedRequestList(b.build()), resultCallback, handler)
            } else {
                s.capture(b.build(), resultCallback, handler)
            }
        } catch (e: Exception) {
            AppLog.e(TAG, "trigger", e)
        }
    }

    /** Pipeline variations for diagnostics (debugFlags command); empty in normal use. */
    @Volatile
    private var debugFlags: Set<String> = emptySet()

    /** Rebuilds the pipeline with diagnostic variations: plainPreview, plainRecorder, noRecorder, noJpeg, jpegVideoSize. */
    fun setDebugFlags(flags: Set<String>) {
        scope.launch {
            mutex.withLock {
                if (recorder?.isBusy == true) return@withLock
                debugFlags = flags
                AppLog.i(TAG, "debug flags: $flags")
                rebuildSafely()
            }
        }
    }

    /** Request keys left out for diagnostics (debugOmit command); empty in normal use. */
    @Volatile
    private var debugOmit: Set<String> = emptySet()

    /** Leaves the named groups of request keys out of every request, to find which one a camera quirk depends on. */
    fun setDebugOmit(groups: Set<String>) {
        scope.launch {
            mutex.withLock {
                debugOmit = groups
                AppLog.i(TAG, "debug omit: $groups")
                applyRequest()
            }
        }
    }

    private fun <T> CaptureRequest.Builder.put(group: String, key: CaptureRequest.Key<T>, value: T) {
        if (group !in debugOmit) set(key, value)
    }

    private fun fillControls(b: CaptureRequest.Builder, still: Boolean) {
        val s = settings
        val video = s.mode == CamSettings.MODE_VIDEO
        val wide = isWide()
        val tr = tapRegion
        b.put("mode", CaptureRequest.CONTROL_MODE, CameraMetadata.CONTROL_MODE_AUTO)

        // Lens and zoom. On the V30 the focal length picks the ultra-wide lens, and a crop of 3x or
        // more makes the camera switch to the telephoto lens by itself.
        if (wide) {
            b.set(CaptureRequest.LENS_FOCAL_LENGTH, info.wideFocal!!)
            // With the ultra-wide active, the full active array means the full ultra-wide view, so
            // zoom between 0.6 and 1 is a proportional crop. (Crops in the enlarged coordinates the
            // camera reports were ignored, and switching lenses afterwards crashed the camera.)
            val wz = caps.wideZoom!!
            if (s.zoom > wz + 0.005) {
                val r = ZoomMath.crop(info.activeW, info.activeH, s.zoom / wz)
                b.set(CaptureRequest.SCALER_CROP_REGION, Rect(r[0], r[1], r[2], r[3]))
            }
        } else {
            if (info.wideFocal != null) b.put("focal", CaptureRequest.LENS_FOCAL_LENGTH, info.mainFocal)
            val r = currentCrop()
            b.put("crop", CaptureRequest.SCALER_CROP_REGION, Rect(r[0], r[1], r[2], r[3]))
        }

        b.put(
            "fps",
            CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE,
            if (video) Range(s.fps, s.fps) else info.photoFpsRange,
        )

        // Focus. The ultra-wide lens has a fixed focus.
        when {
            wide -> {}
            s.focusMode == CamSettings.FOCUS_MANUAL && !highSpeed -> {
                b.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_OFF)
                b.set(CaptureRequest.LENS_FOCUS_DISTANCE, s.focusDistance.toFloat())
            }
            s.focusMode == CamSettings.FOCUS_AUTO && tr != null -> {
                b.set(CaptureRequest.CONTROL_AF_MODE, CameraMetadata.CONTROL_AF_MODE_AUTO)
                b.set(CaptureRequest.CONTROL_AF_REGIONS, arrayOf(tr))
            }
            else -> b.put(
                "af",
                CaptureRequest.CONTROL_AF_MODE,
                if (video) CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_VIDEO else CameraMetadata.CONTROL_AF_MODE_CONTINUOUS_PICTURE,
            )
        }

        // Exposure. Manual exposure works on this phone with the standard keys even though it does
        // not declare MANUAL_SENSOR. In video mode the shutter cannot be longer than one frame.
        if (s.exposureMode == CamSettings.EXPOSURE_MANUAL && !highSpeed) {
            val frameNs = if (video) 1_000_000_000L / s.fps else max(s.shutterNs, 33_333_333L)
            val exp = if (video) min(s.shutterNs, frameNs) else s.shutterNs
            b.set(CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_OFF)
            b.set(CaptureRequest.SENSOR_EXPOSURE_TIME, exp)
            b.set(CaptureRequest.SENSOR_SENSITIVITY, s.iso)
            b.set(CaptureRequest.SENSOR_FRAME_DURATION, max(frameNs, exp))
        } else {
            b.put("ae", CaptureRequest.CONTROL_AE_MODE, CameraMetadata.CONTROL_AE_MODE_ON)
            b.put("aeComp", CaptureRequest.CONTROL_AE_EXPOSURE_COMPENSATION, s.evIndex)
            b.put("aeLock", CaptureRequest.CONTROL_AE_LOCK, s.aeLock)
            if (tr != null && info.maxAeRegions > 0 && !wide) b.set(CaptureRequest.CONTROL_AE_REGIONS, arrayOf(tr))
        }
        b.put("flash", CaptureRequest.FLASH_MODE, if (s.torch) CameraMetadata.FLASH_MODE_TORCH else CameraMetadata.FLASH_MODE_OFF)

        // White balance.
        when (s.wbMode) {
            CamSettings.WB_AUTO -> {
                b.put("awb", CaptureRequest.CONTROL_AWB_MODE, CameraMetadata.CONTROL_AWB_MODE_AUTO)
                b.put("awbLock", CaptureRequest.CONTROL_AWB_LOCK, s.awbLock)
            }
            CamSettings.WB_MANUAL -> applyManualWb(b, s.wbKelvin)
            else -> b.set(CaptureRequest.CONTROL_AWB_MODE, info.awbPresets[s.wbMode] ?: CameraMetadata.CONTROL_AWB_MODE_AUTO)
        }

        if (video && caps.hasStabilization) {
            // A photo taken while electronic stabilization runs makes this phone's camera fail
            // (ERROR_CAMERA_DEVICE), so it is paused around photos (see takePhotoLocked).
            b.put(
                "eis",
                CaptureRequest.CONTROL_VIDEO_STABILIZATION_MODE,
                if (eisActive(still)) CameraMetadata.CONTROL_VIDEO_STABILIZATION_MODE_ON else CameraMetadata.CONTROL_VIDEO_STABILIZATION_MODE_OFF,
            )
        }
        // Only touch optical stabilization when the lens can switch it both ways (the V30 lists only "on").
        if (info.oisSwitchable) {
            b.set(
                CaptureRequest.LENS_OPTICAL_STABILIZATION_MODE,
                if (s.stabilization) CameraMetadata.LENS_OPTICAL_STABILIZATION_MODE_ON else CameraMetadata.LENS_OPTICAL_STABILIZATION_MODE_OFF,
            )
        }
        if (still) {
            b.set(CaptureRequest.JPEG_QUALITY, 95.toByte())
        }
    }

    private fun applyManualWb(b: CaptureRequest.Builder, kelvin: Int) {
        val cal = wbCal
        if (cal == null || !info.supportsManualPostProcessing) {
            // Until calibrated, use the preset closest to the requested temperature.
            val preset = when {
                kelvin < 4000 -> "incandescent"
                kelvin < 6000 -> "daylight"
                else -> "cloudy"
            }
            b.set(CaptureRequest.CONTROL_AWB_MODE, info.awbPresets[preset] ?: CameraMetadata.CONTROL_AWB_MODE_AUTO)
            return
        }
        val g = WbMath.gains(kelvin, cal.points)
        b.set(CaptureRequest.CONTROL_AWB_MODE, CameraMetadata.CONTROL_AWB_MODE_OFF)
        b.set(CaptureRequest.COLOR_CORRECTION_MODE, CameraMetadata.COLOR_CORRECTION_MODE_TRANSFORM_MATRIX)
        b.set(CaptureRequest.COLOR_CORRECTION_GAINS, RggbChannelVector(g[0].toFloat(), 1f, 1f, g[1].toFloat()))
        b.set(CaptureRequest.COLOR_CORRECTION_TRANSFORM, ColorSpaceTransform(cal.transforms[WbMath.nearest(kelvin, cal.points)]))
    }

    /**
     * Learns this camera's white-balance gains: shows each preset briefly and records the gains and
     * colour matrix the camera chose. Done once; the result is saved.
     */
    private suspend fun calibrateWb() {
        if (wbCalibrating || session == null) return
        wbCalibrating = true
        events.onCameraText("正在校准白平衡…")
        val presets = listOf("incandescent" to 2850, "daylight" to 5500, "cloudy" to 6500)
            .filter { info.awbPresets.containsKey(it.first) }
        val points = ArrayList<WbMath.Point>()
        val transforms = ArrayList<IntArray>()
        try {
            for ((name, kelvin) in presets) {
                val mode = info.awbPresets[name]!!
                val b = newRequest(repeatingTemplate(), true, still = false)
                b.set(CaptureRequest.CONTROL_AWB_MODE, mode)
                b.set(CaptureRequest.CONTROL_AWB_LOCK, false)
                session?.setRepeatingRequest(b.build(), resultCallback, handler) ?: return
                delay(400)
                val r = awaitResult(1500) { it.get(CaptureResult.CONTROL_AWB_MODE) == mode } ?: continue
                val gains = r.get(CaptureResult.COLOR_CORRECTION_GAINS) ?: continue
                val tf = r.get(CaptureResult.COLOR_CORRECTION_TRANSFORM) ?: continue
                val g = max(0.01f, (gains.greenEven + gains.greenOdd) / 2)
                points += WbMath.Point(kelvin, (gains.red / g).toDouble(), (gains.blue / g).toDouble())
                val arr = IntArray(18)
                tf.copyElements(arr, 0)
                transforms += arr
            }
            if (points.size >= 2) {
                wbCal = WbCal(points, transforms)
                saveWbCal(points, transforms)
                AppLog.i(TAG, "white balance calibrated: " + points.joinToString { "${it.kelvin}K r=${"%.3f".format(it.r)} b=${"%.3f".format(it.b)}" })
            } else {
                AppLog.w(TAG, "white balance calibration got ${points.size} points")
            }
        } catch (e: Exception) {
            AppLog.e(TAG, "calibrateWb", e)
        } finally {
            wbCalibrating = false
            applyRequest()
            events.onCameraText(describe(settings))
        }
    }

    private suspend fun awaitResult(timeoutMs: Long, pred: (TotalCaptureResult) -> Boolean): TotalCaptureResult? {
        val deadline = SystemClock.elapsedRealtime() + timeoutMs
        while (SystemClock.elapsedRealtime() < deadline) {
            val r = lastResult
            if (r != null && pred(r)) return r
            delay(30)
        }
        return null
    }

    private fun loadWbCal(): WbCal? = try {
        prefs.loadString("wbcal_" + info.cameraId)?.let { s ->
            val a = JSONArray(s)
            val pts = ArrayList<WbMath.Point>()
            val tfs = ArrayList<IntArray>()
            for (i in 0 until a.length()) {
                val o = a.getJSONObject(i)
                pts += WbMath.Point(o.getInt("k"), o.getDouble("r"), o.getDouble("b"))
                val t = o.getJSONArray("t")
                tfs += IntArray(18) { t.getInt(it) }
            }
            if (pts.size >= 2) WbCal(pts, tfs) else null
        }
    } catch (_: Exception) {
        null
    }

    private fun saveWbCal(points: List<WbMath.Point>, transforms: List<IntArray>) {
        val a = JSONArray()
        for (i in points.indices) {
            a.put(JSONObject().put("k", points[i].kelvin).put("r", points[i].r).put("b", points[i].b).put("t", JSONArray(transforms[i].toList())))
        }
        prefs.saveString("wbcal_" + info.cameraId, a.toString())
    }

    // ------------------------------------------------------------------ photos

    private suspend fun takePhotoLocked() {
        val j = jpeg
        if (j == null || session == null) {
            events.onError("photo", if (settings.fps > 30) "60/120 帧录像模式下不能拍照" else "相机还没准备好")
            return
        }
        if (photoBusy) return
        photoBusy = true
        val s = settings
        val flash = s.photoFlash != CamSettings.FLASH_OFF && !s.torch && caps.hasFlash && !isWide() &&
            s.exposureMode == CamSettings.EXPOSURE_AUTO
        val flashMode = if (s.photoFlash == CamSettings.FLASH_ON) CameraMetadata.CONTROL_AE_MODE_ON_ALWAYS_FLASH else CameraMetadata.CONTROL_AE_MODE_ON_AUTO_FLASH
        val pauseEis = eisActive(still = false)
        try {
            if (pauseEis) {
                eisPaused = true
                applyRequest()
                delay(EIS_PAUSE_MS)
            }
            if (flash) runPrecapture(flashMode)
            val recording = recorder?.isBusy == true
            val b = newRequest(
                if (recording) CameraDevice.TEMPLATE_VIDEO_SNAPSHOT else CameraDevice.TEMPLATE_STILL_CAPTURE,
                true,
                still = true,
            )
            val plan = framing()
            // JPEG streams may be 4:3 even on a 16:9 movie. For a forced
            // aspect reproduce the selected field of view before cropping.
            val photo = s.mode == CamSettings.MODE_PHOTO
            val sourceW = if (photo) s.photoWidth else builtGeometry?.inputW ?: s.videoWidth
            val sourceH = if (photo) s.photoHeight else builtGeometry?.inputH ?: s.videoHeight
            // A legacy forced movie without an explicit ratio still means 16:9.
            val shot = if (!photo && plan.ratio == FrameRatio.NATIVE && plan.mode != CamSettings.FRAME_AUTO)
                plan.copy(ratio = if (plan.output % 180 == 0) "16:9" else "9:16") else plan
            val (a, d) = FrameRatio.units(shot.ratio, sourceW, sourceH)
            val reframe = plan.cross || (plan.mode != CamSettings.FRAME_AUTO &&
                (a * j.height != d * j.width || a * sourceH != d * sourceW))
            val photoAngle = if (reframe) 0 else plan.source
            b.set(CaptureRequest.JPEG_ORIENTATION, photoAngle)
            b.addTarget(j.surface)
            if (flash) b.set(CaptureRequest.CONTROL_AE_MODE, flashMode)
            val got = CompletableDeferred<ByteArray>()
            j.setOnImageAvailableListener({ r ->
                val img = r.acquireNextImage()
                try {
                    val buf = img.planes[0].buffer
                    val bytes = ByteArray(buf.remaining())
                    buf.get(bytes)
                    got.complete(bytes)
                } catch (e: Exception) {
                    got.completeExceptionally(e)
                } finally {
                    img.close()
                }
            }, handler)
            val t0 = SystemClock.elapsedRealtime()
            session!!.capture(b.build(), null, handler)
            val bytes = withTimeoutOrNull(8000) { got.await() } ?: throw CameraException("拍照超时")
            val file = MediaNames.uniqueFile(mediaDir, MediaNames.photo())
            val (outW, outH) = withContext(Dispatchers.IO) {
                // Never let a partially written picture appear in the HTTP library.
                val tmp = File.createTempFile(".shot-", ".tmp", mediaDir)
                try {
                    val size = if (reframe) {
                        PhotoFraming.write(bytes, tmp, shot, sourceW, sourceH)
                    } else {
                        tmp.writeBytes(bytes)
                        if (s.flip != CamSettings.FLIP_NONE) mirrorPhoto(tmp, s.flip == CamSettings.FLIP_VERTICAL)
                        j.width to j.height
                    }
                    check(!file.exists() && tmp.renameTo(file)) { "无法完成照片保存" }
                    size
                } finally {
                    if (tmp.exists()) tmp.delete()
                }
            }
            val length = file.length()
            AppLog.i(TAG, "photo ${file.name}: $length bytes in ${SystemClock.elapsedRealtime() - t0} ms")
            events.onPhoto(
                JSONObject().put("file", file.name).put("bytes", length)
                    .put("width", outW).put("height", outH).put("rotation", photoAngle)
                    .put("sourceRotation", plan.source).put("frameMode", plan.mode).put("frameFit", plan.fit)
                    .put("frameRatio", plan.ratio)
                    .put("ms", SystemClock.elapsedRealtime() - t0),
            )
        } catch (_: OutOfMemoryError) {
            events.onError("photo", "内存不足，请降低拍照分辨率后再试")
        } catch (e: Exception) {
            AppLog.e(TAG, "photo", e)
            events.onError("photo", "拍照失败：${e.message}")
        } finally {
            photoBusy = false
            if (eisPaused) eisPaused = false
            if (flash || pauseEis) applyRequest()
        }
    }

    /**
     * Mirrors a photo left-right (or top-bottom) as it is shown, through its EXIF orientation: the
     * camera cannot mirror JPEGs, and rewriting the tag keeps the picture as the camera encoded it.
     */
    private fun mirrorPhoto(file: File, vertical: Boolean) {
        try {
            val exif = ExifInterface(file.path)
            val o = exif.getAttributeInt(ExifInterface.TAG_ORIENTATION, ExifInterface.ORIENTATION_NORMAL)
            val flipped = if (vertical) Orientation.flippedExif(o) else Orientation.mirroredExif(o)
            exif.setAttribute(ExifInterface.TAG_ORIENTATION, flipped.toString())
            exif.saveAttributes()
        } catch (e: Exception) {
            AppLog.e(TAG, "mirror photo", e)
        }
    }

    private fun updateFraming(plan: CaptureFraming = framing(), notify: Boolean = true) {
        val gl = relay ?: return
        if (gl.framing == plan) return
        gl.framing = plan
        if (notify) {
            events.onCameraText(describe(settings))
            events.onPreviewFormat(previewW, previewH, plan.output)
            preview?.requestKeyFrame()
        }
    }

    /** Lets auto-exposure meter with the flash before a flash photo. */
    private suspend fun runPrecapture(aeMode: Int) {
        val s = session ?: return
        val b = newRequest(repeatingTemplate(), true, still = false)
        b.set(CaptureRequest.CONTROL_AE_MODE, aeMode)
        b.set(CaptureRequest.CONTROL_AE_PRECAPTURE_TRIGGER, CameraMetadata.CONTROL_AE_PRECAPTURE_TRIGGER_START)
        s.capture(b.build(), resultCallback, handler)
        delay(200)
        awaitResult(2000) {
            val st = it.get(CaptureResult.CONTROL_AE_STATE)
            st != CameraMetadata.CONTROL_AE_STATE_PRECAPTURE && st != CameraMetadata.CONTROL_AE_STATE_SEARCHING
        }
    }

    // ------------------------------------------------------------------ recording callbacks

    private val recorderListener = object : Recorder.Listener {
        override fun onRecordStarted(info: JSONObject) {
            events.onRecordStarted(info)
        }

        override fun onTailDone() {
            // Fed directly, the camera keeps feeding the encoder, which is suspended again. Fed
            // through GL, the drawing stops until the next recording.
            recordTarget?.enabled = false
        }

        override fun onRecordFinished(info: JSONObject) {
            events.onRecordFinished(info)
        }

        override fun onRecordError(message: String) {
            events.onError("record", message)
        }
    }

    // ------------------------------------------------------------------ status

    // A constrained high-speed session can deliver callbacks through a
    // wrapped session object. Match the installed callback, not that wrapper.
    private var resultCallback = newResultCallback()

    private fun newResultCallback(): CameraCaptureSession.CaptureCallback = object : CameraCaptureSession.CaptureCallback() {
        override fun onCaptureCompleted(s: CameraCaptureSession, request: CaptureRequest, result: TotalCaptureResult) {
            if (this !== resultCallback || session == null) return
            lastResult = result
            val ts = result.get(CaptureResult.SENSOR_TIMESTAMP) ?: return
            frameTimes.addLast(ts)
            while (frameTimes.size > 60) frameTimes.removeFirst()
            val now = SystemClock.elapsedRealtime()
            if (now - lastStatusMs >= 250) {
                lastStatusMs = now
                updateFraming()  // the phone may have been turned
                checkOrientation()
                try {
                    events.onStatus(status(result))
                } catch (e: Exception) {
                    AppLog.e(TAG, "status", e)
                }
            }
        }
    }

    private fun status(r: TotalCaptureResult): JSONObject {
        val fps = if (frameTimes.size >= 2 && frameTimes.last() > frameTimes.first()) {
            (frameTimes.size - 1) * 1e9 / (frameTimes.last() - frameTimes.first())
        } else {
            0.0
        }
        val o = JSONObject().put("type", "status")
        r.get(CaptureResult.SENSOR_SENSITIVITY)?.let { o.put("iso", it) }
        r.get(CaptureResult.SENSOR_EXPOSURE_TIME)?.let { o.put("exposureNs", it) }
        r.get(CaptureResult.SENSOR_FRAME_DURATION)?.let { o.put("frameDurationNs", it) }
        r.get(CaptureResult.LENS_FOCUS_DISTANCE)?.let { o.put("focusDistance", it.toDouble()) }
        r.get(CaptureResult.CONTROL_AF_STATE)?.let { o.put("afState", afStateName(it)) }
        r.get(CaptureResult.CONTROL_AE_STATE)?.let { o.put("aeState", aeStateName(it)) }
        r.get(CaptureResult.COLOR_CORRECTION_GAINS)?.let {
            o.put("wbGains", JSONArray().put(it.red.toDouble()).put(it.blue.toDouble()))
        }
        val phys = r.get(CaptureResult.LOGICAL_MULTI_CAMERA_ACTIVE_PHYSICAL_ID)
        o.put("lens", phys?.let { info.lensOfPhysical[it] } ?: if (isWide()) "wide" else "main")
        o.put("zoom", settings.zoom)
        r.get(CaptureResult.SCALER_CROP_REGION)?.let {
            o.put("cropWidth", it.width()).put("cropHeight", it.height())
        }
        o.put("fps", Math.round(fps * 10) / 10.0)
        val plan = relay?.framing ?: framing()
        o.put("rotation", plan.output)
        o.put("sourceRotation", plan.source)
        if (settings.mode == CamSettings.MODE_VIDEO) {
            builtGeometry?.takeIf { it.scale(plan) <= 1.0 }?.describe(o, plan)
        } else {
            o.put("frameInputWidth", settings.photoWidth).put("frameInputHeight", settings.photoHeight)
        }
        o.put("faceStatus", if (settings.shapeActive) relay?.faceStatus ?: "searching" else "off")
        o.put("faceInferenceMs", if (settings.shapeActive) relay?.faceInferenceMs ?: 0 else 0)
        val rec = recorder?.progress()
        o.put("recording", rec != null)
        if (rec != null) {
            o.put("recordUs", rec[0]).put("recordBytes", rec[1])
            o.put("recordFile", recorder?.currentFileName ?: "")
        }
        return o
    }

    private fun afStateName(s: Int) = when (s) {
        CameraMetadata.CONTROL_AF_STATE_INACTIVE -> "inactive"
        CameraMetadata.CONTROL_AF_STATE_PASSIVE_SCAN -> "scanning"
        CameraMetadata.CONTROL_AF_STATE_PASSIVE_FOCUSED -> "focused"
        CameraMetadata.CONTROL_AF_STATE_ACTIVE_SCAN -> "scanning"
        CameraMetadata.CONTROL_AF_STATE_FOCUSED_LOCKED -> "locked"
        CameraMetadata.CONTROL_AF_STATE_NOT_FOCUSED_LOCKED -> "failed"
        CameraMetadata.CONTROL_AF_STATE_PASSIVE_UNFOCUSED -> "unfocused"
        else -> "?"
    }

    private fun aeStateName(s: Int) = when (s) {
        CameraMetadata.CONTROL_AE_STATE_INACTIVE -> "inactive"
        CameraMetadata.CONTROL_AE_STATE_SEARCHING -> "searching"
        CameraMetadata.CONTROL_AE_STATE_CONVERGED -> "converged"
        CameraMetadata.CONTROL_AE_STATE_LOCKED -> "locked"
        CameraMetadata.CONTROL_AE_STATE_FLASH_REQUIRED -> "flash"
        CameraMetadata.CONTROL_AE_STATE_PRECAPTURE -> "precapture"
        else -> "?"
    }

    private fun framing(s: CamSettings = settings): CaptureFraming {
        recorder?.activeFraming?.let { return it }
        val source = if (s.rotation != CamSettings.ROTATION_AUTO) s.rotation
            else Orientation.forBackCamera(info.sensorOrientation, deviceOrientation)
        return CaptureFraming(source, s.frameMode, s.frameFit, s.flip, s.frameRatio)
    }

    fun rotationDegrees(): Int = framing().output
    fun sourceDegrees(): Int = framing().source

    private fun describe(s: CamSettings): String = (
        if (s.mode == CamSettings.MODE_PHOTO) {
            if (s.frameRatio == FrameRatio.NATIVE) "拍照模式 ${s.photoWidth}×${s.photoHeight}" else "拍照模式"
        } else {
            val shape = builtGeometry
            val w = shape?.width ?: s.videoOutput.first
            val h = shape?.height ?: s.videoOutput.second
            val dimensions = if (rotationDegrees() % 180 != 0) "$h×$w" else "$w×$h"
            val encoding = if (s.codec == CamSettings.CODEC_HEVC) "H.265" else "H.264"
            "录像模式 $dimensions ${s.fps} 帧 $encoding"
        }
        ) + when (s.frameMode) {
            CamSettings.FRAME_LANDSCAPE -> if (s.frameRatio == "1:1") " · 方形" else " · 横屏"
            CamSettings.FRAME_PORTRAIT -> " · 竖屏"
            else -> ""
        } + (if (s.frameRatio == FrameRatio.NATIVE) "" else " " + s.frameRatio) + when (s.flip) {
        CamSettings.FLIP_HORIZONTAL -> " · 左右翻转"
        CamSettings.FLIP_VERTICAL -> " · 上下翻转"
        else -> ""
    }

    companion object {
        private const val TAG = "Camera"
        const val MIN_FREE_BYTES = 500_000_000L

        /** How long electronic stabilization is off before a photo is taken. */
        private const val EIS_PAUSE_MS = 500L

        /** How long electronic stabilization stays off around a lens switch. */
        private const val EIS_HOLD_MS = 1000L
    }
}
