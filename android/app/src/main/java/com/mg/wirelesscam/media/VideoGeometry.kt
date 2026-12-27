package com.mg.wirelesscam.media

import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.core.FrameRatio
import org.json.JSONObject

/** One PRIVATE/SurfaceTexture stream, before any app crop or rotation. */
data class CameraStream(val width: Int, val height: Int, val maxFps: Int)

/**
 * The selected format is a ceiling. The input is in camera order. The output
 * is in codec order, before the MP4 display matrix. Never resample a small
 * central crop up to the dimensions of the original video.
 */
data class VideoGeometry(val inputW: Int, val inputH: Int, val width: Int, val height: Int) {
    fun scale(plan: CaptureFraming): Double {
        val x = width.toDouble() / (if (plan.cross) inputH else inputW)
        val y = height.toDouble() / (if (plan.cross) inputW else inputH)
        return if (plan.contain) minOf(x, y) else maxOf(x, y)
    }

    /** The retained source rectangle and active image exclude black bars.
     * Report their whole pixels in display order. These are stream dimensions,
     * not a measure of optical resolution or of the sensor's zoom crop. */
    fun describe(o: JSONObject, plan: CaptureFraming): JSONObject {
        val sourceW = if (plan.source % 180 == 0) inputW else inputH
        val sourceH = if (plan.source % 180 == 0) inputH else inputW
        val w = if (plan.output % 180 == 0) width else height
        val h = if (plan.output % 180 == 0) height else width
        val k = scale(plan)
        fun pixels(value: Double) = (value + 1e-6).toInt()
        return o.put("frameInputWidth", inputW).put("frameInputHeight", inputH)
            .put("sampleWidth", minOf(sourceW, pixels(w / k))).put("sampleHeight", minOf(sourceH, pixels(h / k)))
            .put("imageWidth", minOf(w, pixels(sourceW * k))).put("imageHeight", minOf(h, pixels(sourceH * k)))
            .put("recordWidth", w).put("recordHeight", h)
    }

    companion object {
        fun choose(
            s: CamSettings, plan: CaptureFraming, streams: List<CameraStream>,
            supported: (Int, Int) -> Boolean = { _, _ -> true },
        ): VideoGeometry {
            val base = CameraStream(s.videoWidth, s.videoHeight, s.fps)
            val (targetW, targetH) = s.videoOutput
            if (s.mode != CamSettings.MODE_VIDEO || s.frameMode == CamSettings.FRAME_AUTO ||
                (!plan.cross && s.videoWidth == targetW && s.videoHeight == targetH)
            ) return VideoGeometry(base.width, base.height, s.videoWidth, s.videoHeight)

            val (a, b) = FrameRatio.units(s.frameRatio, s.videoWidth, s.videoHeight)
            val ceiling = minOf(targetW / a, targetH / b)
            fun capacity(stream: CameraStream): Int {
                val x = (if (plan.cross) stream.height else stream.width) / a
                val y = (if (plan.cross) stream.width else stream.height) / b
                // With bars only the axis that touches the canvas limits the scale.
                val units = if (plan.contain) maxOf(x, y) else minOf(x, y)
                return minOf(units, ceiling) / 2 * 2
            }

            // Keep the existing validated stream for high-speed sessions. Otherwise
            // prefer the widest field of view at equal output, then the least
            // expensive stream that supplies enough pixels for this orientation.
            val pool = if (s.isHighSpeed) listOf(base) else (streams + base).filter {
                it.width >= it.height && it.height > 0 && it.maxFps >= s.fps
            }
            val input = pool.maxWith(compareBy<CameraStream> { capacity(it) }
                .thenBy { if (it.width * 3 == it.height * 4) 1 else 0 }
                .thenBy { -it.width.toLong() * it.height })
            for (n in capacity(input) downTo 2 step 2) {
                val w = n * a
                val h = n * b
                if (supported(w, h)) return VideoGeometry(input.width, input.height, w, h)
            }
            throw IllegalArgumentException("编码器不支持当前画幅的尺寸")
        }
    }
}
