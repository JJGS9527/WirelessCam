package com.mg.wirelesscam.media

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.os.Bundle
import android.os.HandlerThread
import android.view.Surface
import com.mg.wirelesscam.core.AppLog

/** One encoded preview frame (H.264 Annex-B). Keyframes start with SPS/PPS so a decoder can join at any keyframe. */
class PreviewPacket(val ptsUs: Long, val keyFrame: Boolean, val data: ByteArray)

/**
 * H.264 encoder for the live preview sent to the computer. It is fed through [inputSurface] by the
 * GL relay. Packets are delivered to [sink] on the encoder thread.
 *
 * This phone's encoder rejects KEY_LOW_LATENCY and KEY_PREPEND_HEADER_TO_SYNC_FRAMES (step 1), so
 * the SPS/PPS are cached here and put in front of every keyframe.
 */
class PreviewEncoder(
    val width: Int,
    val height: Int,
    bitrate: Int,
    detailedConfig: Boolean = true,
    private val sink: (PreviewPacket) -> Unit,
) {
    private val thread = HandlerThread("preview-enc")
    private val codec: MediaCodec = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_VIDEO_AVC)
    val inputSurface: Surface
    private var config: ByteArray? = null

    @Volatile
    private var released = false

    init {
        inputSurface = startSurfaceEncoder(codec, thread, object : MediaCodec.Callback() {
            override fun onInputBufferAvailable(c: MediaCodec, index: Int) {}

            override fun onOutputBufferAvailable(c: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
                try {
                    val buf = c.getOutputBuffer(index)
                    if (buf != null && info.size > 0) {
                        buf.position(info.offset)
                        buf.limit(info.offset + info.size)
                        val bytes = ByteArray(info.size)
                        buf.get(bytes)
                        if ((info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) {
                            config = bytes
                        } else {
                            val key = (info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0
                            val cfg = config
                            val data = if (key && cfg != null) cfg + bytes else bytes
                            sink(PreviewPacket(info.presentationTimeUs, key, data))
                        }
                    }
                } catch (e: Exception) {
                    if (!released) AppLog.e(TAG, "preview output", e)
                } finally {
                    try {
                        c.releaseOutputBuffer(index, false)
                    } catch (_: Exception) {
                    }
                }
            }

            override fun onError(c: MediaCodec, e: MediaCodec.CodecException) {
                AppLog.e(TAG, "preview encoder error", e)
            }

            override fun onOutputFormatChanged(c: MediaCodec, format: MediaFormat) {}
        }) {
            try {
                codec.configure(format(bitrate, detailed = detailedConfig), null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            } catch (e: Exception) {
                AppLog.w(TAG, "preview encoder: falling back to plain settings", e)
                codec.configure(format(bitrate, detailed = false), null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            }
        }
    }

    private fun format(bitrate: Int, detailed: Boolean): MediaFormat {
        val f = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height)
        f.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
        f.setInteger(MediaFormat.KEY_BIT_RATE, bitrate)
        f.setInteger(MediaFormat.KEY_FRAME_RATE, 30)
        f.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2)
        if (detailed) {
            f.setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR)
            f.setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline)
            f.setInteger(MediaFormat.KEY_LEVEL, MediaCodecInfo.CodecProfileLevel.AVCLevel31)
            f.setInteger(MediaFormat.KEY_PRIORITY, 0)
            f.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0)
        }
        return f
    }

    fun requestKeyFrame() {
        if (released) return
        try {
            codec.setParameters(Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0) })
        } catch (e: Exception) {
            AppLog.w(TAG, "request keyframe", e)
        }
    }

    fun release() {
        released = true
        try {
            codec.stop()
        } catch (_: Exception) {
        }
        try {
            codec.release()
        } catch (_: Exception) {
        }
        inputSurface.release()
        thread.quitSafely()
    }

    companion object {
        private const val TAG = "PreviewEncoder"
    }
}
