package com.mg.wirelesscam.net

import org.json.JSONObject
import java.io.DataInputStream
import java.io.IOException
import java.nio.ByteBuffer

/**
 * Wire format of the control connection (TCP, both directions). See docs/protocol.md.
 *
 * ```
 * u32 length   big-endian; counts the type byte and the payload
 * u8  type     1 = JSON (UTF-8), 2 = video
 * ...payload
 * ```
 * Video payload: u8 flags (bit 0 = keyframe), i64 presentation time in microseconds, then H.264
 * Annex-B data. Keyframes include SPS and PPS.
 */
object Frames {
    const val JSON = 1
    const val VIDEO = 2
    const val FLAG_KEYFRAME = 1
    const val MAX_LENGTH = 16 * 1024 * 1024

    class Frame(val type: Int, val payload: ByteArray)

    fun json(j: JSONObject): ByteArray {
        val body = j.toString().toByteArray(Charsets.UTF_8)
        val buf = ByteBuffer.allocate(5 + body.size)
        buf.putInt(1 + body.size)
        buf.put(JSON.toByte())
        buf.put(body)
        return buf.array()
    }

    fun video(ptsUs: Long, keyFrame: Boolean, data: ByteArray): ByteArray {
        val buf = ByteBuffer.allocate(4 + 1 + 1 + 8 + data.size)
        buf.putInt(1 + 1 + 8 + data.size)
        buf.put(VIDEO.toByte())
        buf.put(if (keyFrame) FLAG_KEYFRAME.toByte() else 0)
        buf.putLong(ptsUs)
        buf.put(data)
        return buf.array()
    }

    fun read(input: DataInputStream): Frame {
        val len = input.readInt()
        if (len < 1 || len > MAX_LENGTH) throw IOException("bad frame length $len")
        val type = input.readUnsignedByte()
        val payload = ByteArray(len - 1)
        input.readFully(payload)
        return Frame(type, payload)
    }

    fun parseJson(f: Frame): JSONObject? =
        if (f.type != JSON) null else try {
            JSONObject(String(f.payload, Charsets.UTF_8))
        } catch (_: Exception) {
            null
        }
}
