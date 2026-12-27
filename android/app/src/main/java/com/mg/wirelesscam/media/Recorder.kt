package com.mg.wirelesscam.media

import android.annotation.SuppressLint
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.AudioTimestamp
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.MediaMuxer
import android.media.MediaRecorder
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import android.view.Surface
import com.mg.wirelesscam.core.AppLog
import org.json.JSONObject
import java.io.File
import java.nio.ByteBuffer
import kotlin.math.max
import kotlin.math.min

/**
 * Records MP4 files: video from [inputSurface] (fed directly by the camera) plus the phone's
 * microphone. The phone audio is only kept so the computer can line up its own microphone track.
 *
 * The video encoder lives as long as the camera session and the camera feeds it all the time, so
 * starting and stopping a recording does not touch the session (no pause in the preview). Between
 * recordings the encoder is suspended and drops the frames. (Leaving the stream configured but
 * unfed slowed this phone's camera to about 5 fps.)
 * - start: open a muxer and the microphone, resume the encoder and ask for a keyframe. The file
 *   starts at the first keyframe after the start time.
 * - stop: note the stop time and keep receiving frames until one later than it comes out, which
 *   proves every earlier frame has left the encoder. Then the encoder is suspended again.
 *
 * All timestamps are CLOCK_MONOTONIC (System.nanoTime), which is what the camera stamps on frames
 * sent to a video encoder and what AudioRecord reports with TIMEBASE_MONOTONIC.
 */
class Recorder(
    private val spec: VideoSpec,
    private val dir: File,
    private val listener: Listener,
    tuned: Boolean = true,
) {
    data class VideoSpec(
        val mime: String, val codec: String, val width: Int, val height: Int, val fps: Int, val bitrate: Int,
        val geometry: VideoGeometry = VideoGeometry(width, height, width, height),
    )

    interface Listener {
        fun onRecordStarted(info: JSONObject)

        /** The recording no longer needs camera frames. */
        fun onTailDone()

        fun onRecordFinished(info: JSONObject)

        fun onRecordError(message: String)
    }

    private class Sample(val track: Int, val data: ByteArray, val flags: Int, val ptsUs: Long)

    private inner class Take(val file: File, val framing: CaptureFraming, val startUs: Long) {
        val rotation = framing.output
        val muxer = MediaMuxer(file.path, MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4).apply { setOrientationHint(rotation) }
        var muxerStarted = false
        var videoTrack = -1
        var audioTrack = -1
        var audioEnabled = true
        var audioFormat: MediaFormat? = null
        var audio: AudioCapture? = null
        var t0Us = -1L
        var stopUs = Long.MAX_VALUE
        var videoDone = false
        var audioDone = false
        var videoFrames = 0
        var audioFrames = 0
        var lastVideoPts = -1L
        var lastAudioRel = -1L
        var firstAudioRel = -1L
        var bytes = 0L
        val pending = ArrayList<Sample>()
        val wallStartMs = System.currentTimeMillis()

        fun durationUs() = if (t0Us >= 0 && lastVideoPts >= 0) lastVideoPts - t0Us else 0L
    }

    private val videoThread = HandlerThread("rec-video")
    private val videoHandler by lazy { Handler(videoThread.looper) }
    private val codec: MediaCodec = MediaCodec.createEncoderByType(spec.mime)
    val inputSurface: Surface
    private val lock = Any()
    private var videoFormat: MediaFormat? = null
    private var take: Take? = null

    @Volatile
    private var released = false

    val isBusy: Boolean get() = synchronized(lock) { take != null }
    val activeFraming: CaptureFraming? get() = synchronized(lock) { take?.framing }

    val currentFileName: String? get() = synchronized(lock) { take?.file?.name }

    /** [elapsed microseconds, bytes written] of the current recording, or null. */
    fun progress(): LongArray? = synchronized(lock) { take?.let { longArrayOf(it.durationUs(), it.bytes) } }

    init {
        inputSurface = startSurfaceEncoder(codec, videoThread, object : MediaCodec.Callback() {
            override fun onInputBufferAvailable(c: MediaCodec, index: Int) {}

            override fun onOutputFormatChanged(c: MediaCodec, format: MediaFormat) {
                synchronized(lock) {
                    videoFormat = format
                    take?.let { tryStartMuxer(it) }
                }
            }

            override fun onOutputBufferAvailable(c: MediaCodec, index: Int, info: MediaCodec.BufferInfo) {
                try {
                    val buf = c.getOutputBuffer(index)
                    if (buf != null && info.size > 0 && (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) == 0) {
                        onVideoSample(buf, info)
                    }
                } catch (e: Exception) {
                    AppLog.e(TAG, "video output", e)
                } finally {
                    try {
                        c.releaseOutputBuffer(index, false)
                    } catch (_: Exception) {
                    }
                }
            }

            override fun onError(c: MediaCodec, e: MediaCodec.CodecException) {
                AppLog.e(TAG, "video encoder error", e)
                val t = synchronized(lock) { take } ?: return
                listener.onRecordError("录像编码器出错：${e.diagnosticInfo}")
                markVideoDone(t)
            }
        }) {
            try {
                codec.configure(format(tuned = tuned), null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            } catch (e: Exception) {
                AppLog.w(TAG, "video encoder: falling back to plain settings", e)
                codec.configure(format(tuned = false), null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            }
        }
        setSuspended(true)
        AppLog.i(TAG, "encoder ready: ${codec.name} $spec")
    }

    /**
     * The camera sends frames to [inputSurface] all the time: on this phone a video stream that is
     * configured but not fed slowed the whole camera to about 5 fps. Between recordings the
     * encoder is suspended, which drops those frames without encoding them.
     */
    private fun setSuspended(suspended: Boolean) {
        if (released) return
        try {
            codec.setParameters(android.os.Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_SUSPEND, if (suspended) 1 else 0) })
        } catch (e: Exception) {
            AppLog.w(TAG, "suspend=$suspended", e)
        }
    }

    private fun format(tuned: Boolean): MediaFormat {
        val f = MediaFormat.createVideoFormat(spec.mime, spec.width, spec.height)
        f.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
        f.setInteger(MediaFormat.KEY_BIT_RATE, spec.bitrate)
        f.setInteger(MediaFormat.KEY_FRAME_RATE, spec.fps)
        f.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 1)
        if (tuned) {
            f.setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_VBR)
            // Run the encoder faster than real time; without this H.265 4K fell behind in step 1.
            f.setInteger(MediaFormat.KEY_PRIORITY, 0)
            f.setInteger(MediaFormat.KEY_OPERATING_RATE, if (spec.fps >= 60) spec.fps else min(spec.fps * 2, 60))
            f.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0)
            if (spec.mime == MediaFormat.MIMETYPE_VIDEO_AVC) {
                f.setInteger(MediaFormat.KEY_PROFILE, MediaCodecInfo.CodecProfileLevel.AVCProfileHigh)
                f.setInteger(MediaFormat.KEY_LEVEL, avcLevel())
            }
        }
        return f
    }

    /** Lowest H.264 level that covers the macroblock rate. */
    private fun avcLevel(): Int {
        val mbps = ((spec.width + 15) / 16).toLong() * ((spec.height + 15) / 16) * spec.fps
        return when {
            mbps <= 108_000 -> MediaCodecInfo.CodecProfileLevel.AVCLevel31
            mbps <= 216_000 -> MediaCodecInfo.CodecProfileLevel.AVCLevel32
            mbps <= 245_760 -> MediaCodecInfo.CodecProfileLevel.AVCLevel4
            mbps <= 522_240 -> MediaCodecInfo.CodecProfileLevel.AVCLevel42
            mbps <= 589_824 -> MediaCodecInfo.CodecProfileLevel.AVCLevel5
            mbps <= 983_040 -> MediaCodecInfo.CodecProfileLevel.AVCLevel51
            else -> MediaCodecInfo.CodecProfileLevel.AVCLevel52
        }
    }

    /** Starts a new file; the caller must then make the camera send frames to [inputSurface]. */
    fun start(rotation: Int): String = start(CaptureFraming(rotation))

    fun start(framing: CaptureFraming): String {
        check(spec.geometry.scale(framing) <= 1.0) { "画幅已变化，请等取景稳定后重试" }
        val file = MediaNames.uniqueFile(dir, MediaNames.video())
        val t = Take(file, framing, System.nanoTime() / 1000)
        synchronized(lock) {
            check(take == null) { "已经在录像" }
            take = t
        }
        try {
            val a = AudioCapture(t)
            t.audio = a
            a.start()
        } catch (e: Exception) {
            AppLog.w(TAG, "phone microphone unavailable, recording video only", e)
            synchronized(lock) {
                t.audioEnabled = false
                t.audioDone = true
            }
        }
        setSuspended(false)
        requestKeyFrame()
        AppLog.i(TAG, "recording ${file.name} rotation=${framing.output} frame=${framing.mode}")
        return file.name
    }

    /** Ends the current recording; completion is reported through [Listener.onRecordFinished]. */
    fun requestStop() {
        val t = synchronized(lock) {
            val t = take ?: return
            if (t.stopUs != Long.MAX_VALUE) return
            t.stopUs = System.nanoTime() / 1000
            t
        }
        t.audio?.stopAt(t.stopUs)
        // If no later frame ever arrives (camera stopped), finish anyway.
        videoHandler.postDelayed({ markVideoDone(t) }, 4000)
        AppLog.i(TAG, "stop requested for ${t.file.name}")
    }

    private fun requestKeyFrame() {
        try {
            codec.setParameters(android.os.Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0) })
        } catch (e: Exception) {
            AppLog.w(TAG, "request keyframe", e)
        }
    }

    private fun onVideoSample(buf: ByteBuffer, info: MediaCodec.BufferInfo) {
        var started: JSONObject? = null
        var tail = false
        var finished: Take? = null
        synchronized(lock) {
            val t = take ?: return
            if (t.videoDone) return
            val pts = info.presentationTimeUs
            val key = (info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0
            if (t.t0Us < 0) {
                // Skip anything left over from before this recording until the requested keyframe.
                if (!key || pts < t.startUs) return
                t.t0Us = pts
                started = startedInfo(t)
            }
            if (pts > t.stopUs) {
                t.videoDone = true
                tail = true
                if (t.audioDone) finished = t
            } else {
                writeOrQueue(t, VIDEO, buf, info.offset, info.size, info.flags, pts)
                t.videoFrames++
                t.lastVideoPts = pts
            }
        }
        started?.let { listener.onRecordStarted(it) }
        if (tail) {
            setSuspended(true)
            listener.onTailDone()
        }
        finished?.let { finish(it) }
    }

    private fun markVideoDone(t: Take) {
        var finished = false
        synchronized(lock) {
            if (take !== t || t.videoDone) return
            t.videoDone = true
            finished = t.audioDone
        }
        AppLog.w(TAG, "video ended without a later frame (${t.file.name})")
        setSuspended(true)
        listener.onTailDone()
        if (finished) finish(t)
    }

    /** Call with [lock] held. */
    private fun writeOrQueue(t: Take, track: Int, buf: ByteBuffer, offset: Int, size: Int, flags: Int, absPtsUs: Long) {
        if (!t.muxerStarted) {
            val bytes = ByteArray(size)
            buf.position(offset)
            buf.limit(offset + size)
            buf.get(bytes)
            t.pending += Sample(track, bytes, flags, absPtsUs)
            tryStartMuxer(t)
            return
        }
        writeNow(t, track, buf, offset, size, flags, absPtsUs)
    }

    /** Call with [lock] held. */
    private fun writeNow(t: Take, track: Int, buf: ByteBuffer, offset: Int, size: Int, flags: Int, absPtsUs: Long) {
        val rel = absPtsUs - t.t0Us
        if (rel < 0) return
        val index = if (track == VIDEO) {
            t.videoTrack
        } else {
            if (!t.audioEnabled || t.audioTrack < 0 || rel <= t.lastAudioRel) return
            t.lastAudioRel = rel
            if (t.firstAudioRel < 0) t.firstAudioRel = rel
            t.audioFrames++
            t.audioTrack
        }
        val bi = MediaCodec.BufferInfo()
        bi.set(offset, size, rel, flags and MediaCodec.BUFFER_FLAG_KEY_FRAME)
        buf.position(offset)
        buf.limit(offset + size)
        t.muxer.writeSampleData(index, buf, bi)
        t.bytes += size
    }

    /** Call with [lock] held. Starts the muxer once the video format, the first keyframe and (if any) the audio format are known. */
    private fun tryStartMuxer(t: Take) {
        if (t.muxerStarted || t.t0Us < 0) return
        val vf = videoFormat ?: return
        if (t.audioEnabled && t.audioFormat == null) {
            // Give the microphone two seconds, then record without it.
            val waited = (t.pending.lastOrNull { it.track == VIDEO }?.ptsUs ?: t.t0Us) - t.t0Us
            if (waited < 2_000_000) return
            AppLog.w(TAG, "no audio format after 2 s, recording video only")
            t.audioEnabled = false
        }
        t.videoTrack = t.muxer.addTrack(vf)
        if (t.audioEnabled) t.audioTrack = t.muxer.addTrack(t.audioFormat!!)
        t.muxer.start()
        t.muxerStarted = true
        val list = t.pending.sortedBy { it.ptsUs }
        t.pending.clear()
        for (s in list) writeNow(t, s.track, ByteBuffer.wrap(s.data), 0, s.data.size, s.flags, s.ptsUs)
    }

    private fun startedInfo(t: Take) = JSONObject()
        .put("file", t.file.name)
        .put("t0MonoNs", t.t0Us * 1000)
        .put("startDelayMs", (t.t0Us - t.startUs) / 1000)
        .put("width", spec.width)
        .put("height", spec.height)
        .put("fps", spec.fps)
        .put("codec", spec.codec)
        .put("rotation", t.rotation)
        .put("sourceRotation", t.framing.source)
        .put("frameMode", t.framing.mode).put("frameFit", t.framing.fit).put("frameRatio", t.framing.ratio)
        .apply { spec.geometry.describe(this, t.framing) }

    private fun finish(t: Take) {
        var info: JSONObject? = null
        var error: String? = null
        synchronized(lock) {
            if (take !== t) return
            take = null
            try {
                if (t.muxerStarted) {
                    t.muxer.stop()
                    info = JSONObject()
                        .put("file", t.file.name)
                        .put("sidecar", MediaNames.sidecarOf(t.file.name))
                        .put("bytes", t.file.length())
                        .put("t0MonoNs", t.t0Us * 1000)
                        .put("durationUs", t.durationUs())
                        .put("videoFrames", t.videoFrames)
                        .put("audioFrames", t.audioFrames)
                        .put("phoneAudio", t.audioEnabled)
                        .put("firstAudioUs", t.firstAudioRel)
                        .put("audioSampleRate", AUDIO_RATE)
                        .put("width", spec.width)
                        .put("height", spec.height)
                        .put("fps", spec.fps)
                        .put("codec", spec.codec)
                        .put("bitrate", spec.bitrate)
                        .put("rotation", t.rotation)
                        .put("sourceRotation", t.framing.source)
                        .put("frameMode", t.framing.mode).put("frameFit", t.framing.fit).put("frameRatio", t.framing.ratio)
                        .apply { spec.geometry.describe(this, t.framing) }
                        .put("startedAtMs", t.wallStartMs)
                        .put("device", Build.MODEL)
                } else {
                    error = "录像没有内容：没有收到画面"
                }
            } catch (e: Exception) {
                AppLog.e(TAG, "muxer stop", e)
                error = "保存录像失败：${e.message}"
            } finally {
                try {
                    t.muxer.release()
                } catch (_: Exception) {
                }
            }
        }
        val i = info
        if (i != null) {
            try {
                File(dir, MediaNames.sidecarOf(t.file.name)).writeText(i.toString(2))
            } catch (e: Exception) {
                AppLog.e(TAG, "sidecar", e)
            }
            AppLog.i(TAG, "finished ${t.file.name}: ${i.optLong("bytes")} bytes, ${t.videoFrames} frames, ${t.durationUs() / 1000} ms")
            listener.onRecordFinished(i)
        } else {
            t.file.delete()
            listener.onRecordError(error ?: "录像失败")
        }
    }

    /** Waits up to [timeoutMs] for the current recording to finish (used when shutting down). */
    fun awaitIdle(timeoutMs: Long): Boolean {
        val deadline = SystemClock.elapsedRealtime() + timeoutMs
        while (isBusy && SystemClock.elapsedRealtime() < deadline) Thread.sleep(50)
        return !isBusy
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
        videoThread.quitSafely()
    }

    /** Phone microphone -> AAC, on its own thread, timestamped with the monotonic clock. */
    @SuppressLint("MissingPermission")
    private inner class AudioCapture(private val t: Take) : Thread("rec-audio") {
        private val record: AudioRecord
        private val aac: MediaCodec

        @Volatile
        private var stopUs = Long.MAX_VALUE

        init {
            val min = AudioRecord.getMinBufferSize(AUDIO_RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT)
            record = AudioRecord(
                MediaRecorder.AudioSource.CAMCORDER,
                AUDIO_RATE,
                AudioFormat.CHANNEL_IN_MONO,
                AudioFormat.ENCODING_PCM_16BIT,
                max(min * 4, AUDIO_RATE * 2 / 5),
            )
            if (record.state != AudioRecord.STATE_INITIALIZED) {
                record.release()
                throw IllegalStateException("麦克风不可用")
            }
            aac = try {
                MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_AAC)
            } catch (e: Exception) {
                record.release()
                throw e
            }
            val f = MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_AAC, AUDIO_RATE, 1)
            f.setInteger(MediaFormat.KEY_AAC_PROFILE, MediaCodecInfo.CodecProfileLevel.AACObjectLC)
            f.setInteger(MediaFormat.KEY_BIT_RATE, 128_000)
            f.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 16384)
            try {
                aac.configure(f, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
                aac.start()
            } catch (e: Exception) {
                record.release()
                aac.release()
                throw e
            }
        }

        fun stopAt(us: Long) {
            stopUs = us
        }

        override fun run() {
            val chunk = ByteArray(AUDIO_RATE / 50 * 2) // 20 ms of 16-bit mono
            val ts = AudioTimestamp()
            var haveTs = false
            var frames = 0L
            try {
                record.startRecording()
                while (!released) {
                    val n = record.read(chunk, 0, chunk.size)
                    if (n < 0) {
                        AppLog.w(TAG, "AudioRecord.read returned $n")
                        break
                    }
                    if (n == 0) continue
                    if (record.getTimestamp(ts, AudioTimestamp.TIMEBASE_MONOTONIC) == AudioRecord.SUCCESS) haveTs = true
                    val startFrame = frames
                    frames += n / 2
                    val ptsUs = if (haveTs) {
                        (ts.nanoTime + (startFrame - ts.framePosition) * 1_000_000_000L / AUDIO_RATE) / 1000
                    } else {
                        System.nanoTime() / 1000 - (n / 2) * 1_000_000L / AUDIO_RATE
                    }
                    if (ptsUs > stopUs) break
                    queuePcm(chunk, n, ptsUs)
                    drain(false)
                }
                val idx = aac.dequeueInputBuffer(50_000)
                if (idx >= 0) aac.queueInputBuffer(idx, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM)
                drain(true)
            } catch (e: Exception) {
                AppLog.e(TAG, "audio capture", e)
            } finally {
                try {
                    record.stop()
                } catch (_: Exception) {
                }
                record.release()
                try {
                    aac.stop()
                } catch (_: Exception) {
                }
                aac.release()
            }
            var finished = false
            synchronized(lock) {
                t.audioDone = true
                finished = t.videoDone && take === t
            }
            if (finished) finish(t)
        }

        private fun queuePcm(data: ByteArray, len: Int, ptsUs: Long) {
            var off = 0
            var tries = 0
            while (off < len && tries < 50) {
                val idx = aac.dequeueInputBuffer(10_000)
                if (idx < 0) {
                    drain(false)
                    tries++
                    continue
                }
                val ib = aac.getInputBuffer(idx)!!
                ib.clear()
                val n = min(ib.remaining(), len - off)
                ib.put(data, off, n)
                aac.queueInputBuffer(idx, 0, n, ptsUs + (off / 2) * 1_000_000L / AUDIO_RATE, 0)
                off += n
            }
        }

        private fun drain(untilEos: Boolean) {
            val info = MediaCodec.BufferInfo()
            val deadline = SystemClock.elapsedRealtime() + 1500
            while (true) {
                val idx = aac.dequeueOutputBuffer(info, if (untilEos) 10_000 else 0)
                if (idx == MediaCodec.INFO_TRY_AGAIN_LATER) {
                    if (!untilEos || SystemClock.elapsedRealtime() > deadline) return
                } else if (idx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    synchronized(lock) {
                        t.audioFormat = aac.outputFormat
                        tryStartMuxer(t)
                    }
                } else if (idx >= 0) {
                    val buf = aac.getOutputBuffer(idx)
                    if (buf != null && info.size > 0 && (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) == 0) {
                        synchronized(lock) {
                            if (take === t) writeOrQueue(t, AUDIO, buf, info.offset, info.size, info.flags, info.presentationTimeUs)
                        }
                    }
                    aac.releaseOutputBuffer(idx, false)
                    if ((info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) return
                }
            }
        }
    }

    companion object {
        private const val TAG = "Recorder"
        private const val VIDEO = 0
        private const val AUDIO = 1
        const val AUDIO_RATE = 48000
    }
}
