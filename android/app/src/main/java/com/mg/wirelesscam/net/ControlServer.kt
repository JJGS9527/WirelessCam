package com.mg.wirelesscam.net

import android.os.SystemClock
import com.mg.wirelesscam.core.AppLog
import com.mg.wirelesscam.core.Prefs
import com.mg.wirelesscam.media.PreviewPacket
import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.EOFException
import java.io.IOException
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.net.SocketTimeoutException
import kotlin.concurrent.thread

/**
 * TCP server for the computer: JSON commands and events plus the live preview stream.
 * One computer at a time; a newly authenticated connection replaces the old one.
 *
 * The first message must be {"type":"hello"} with either a saved "token" or the six-digit "pin"
 * shown on the phone. A successful pin pairing returns a new token in "welcome".
 */
class ControlServer(
    private val port: Int,
    private val prefs: Prefs,
    private val callbacks: Callbacks,
) {
    interface Callbacks {
        fun welcome(): JSONObject
        fun onClientConnected(address: String)
        fun onClientDisconnected(address: String)
        fun onMessage(msg: JSONObject)
        fun onKeyframeNeeded()
    }

    @Volatile
    private var server: ServerSocket? = null

    @Volatile
    private var current: Client? = null

    @Volatile
    private var running = false
    private var failedPins = 0
    private var blockedUntilMs = 0L

    val clientAddress: String? get() = current?.address

    fun start() {
        running = true
        thread(name = "control-accept", isDaemon = true) {
            try {
                val ss = ServerSocket()
                ss.reuseAddress = true
                ss.bind(InetSocketAddress(port))
                server = ss
                AppLog.i(TAG, "listening on port $port")
                while (running) {
                    val s = try {
                        ss.accept()
                    } catch (e: IOException) {
                        if (running) AppLog.w(TAG, "accept: ${e.message}")
                        break
                    }
                    Client(s).start()
                }
            } catch (e: Exception) {
                AppLog.e(TAG, "control server stopped", e)
            }
        }
    }

    fun stop() {
        running = false
        try {
            server?.close()
        } catch (_: Exception) {
        }
        current?.closeNow()
    }

    fun sendJson(j: JSONObject) {
        current?.sendJson(j)
    }

    fun sendVideo(p: PreviewPacket) {
        current?.sendVideo(p)
    }

    private inner class Client(private val socket: Socket) {
        val address: String = socket.inetAddress?.hostAddress ?: "?"
        private val input = DataInputStream(BufferedInputStream(socket.getInputStream(), 64 * 1024))
        private val output = BufferedOutputStream(socket.getOutputStream(), 256 * 1024)
        private val lock = Object()
        private val jsonQ = ArrayDeque<ByteArray>()
        private val videoQ = ArrayDeque<ByteArray>()
        private var videoBytes = 0L
        private var needKey = true

        @Volatile
        var authed = false

        @Volatile
        private var closed = false

        fun start() {
            try {
                socket.tcpNoDelay = true
                // Keep only a short burst in the kernel. Preview is disposable,
                // camera commands and the recorded MP4 are not part of this queue.
                socket.sendBufferSize = 96 * 1024
                socket.soTimeout = 10_000
            } catch (_: Exception) {
            }
            thread(name = "control-read", isDaemon = true) { readLoop() }
            thread(name = "control-write", isDaemon = true) { writeLoop() }
        }

        fun sendJson(j: JSONObject) {
            val f = Frames.json(j)
            synchronized(lock) {
                if (closed) return
                jsonQ.addLast(f)
                lock.notifyAll()
            }
        }

        fun sendVideo(p: PreviewPacket) {
            if (!authed || closed) return
            var askKey = false
            synchronized(lock) {
                if (needKey) {
                    if (!p.keyFrame) return
                    needKey = false
                }
                if (videoQ.size >= MAX_VIDEO_FRAMES || videoBytes + p.data.size > MAX_VIDEO_BACKLOG) {
                    // Discard dependent pictures together. A keyframe arriving
                    // at the limit can be used immediately without a second wait.
                    videoQ.clear()
                    videoBytes = 0
                    needKey = !p.keyFrame
                    askKey = needKey
                }
                if (!needKey) {
                    val f = Frames.video(p.ptsUs, p.keyFrame, p.data)
                    videoQ.addLast(f)
                    videoBytes += f.size
                    lock.notifyAll()
                }
            }
            if (askKey) {
                AppLog.w(TAG, "network too slow, dropped the preview backlog")
                callbacks.onKeyframeNeeded()
            }
        }

        private fun readLoop() {
            try {
                val hello = Frames.parseJson(Frames.read(input))
                if (hello == null || hello.optString("type") != "hello") throw IOException("expected hello")
                if (!authenticate(hello)) return
                socket.soTimeout = READ_TIMEOUT_MS
                while (!closed) {
                    val f = Frames.read(input)
                    val recvNs = System.nanoTime()
                    val j = Frames.parseJson(f) ?: continue
                    if (j.optString("type") == "ping") {
                        sendJson(pong(j, recvNs))
                        continue
                    }
                    try {
                        callbacks.onMessage(j)
                    } catch (e: Exception) {
                        AppLog.e(TAG, "message ${j.optString("type")}", e)
                        sendJson(JSONObject().put("type", "error").put("code", "internal").put("message", e.toString()))
                    }
                }
            } catch (e: SocketTimeoutException) {
                AppLog.w(TAG, "client $address timed out")
            } catch (_: EOFException) {
            } catch (e: Exception) {
                if (!closed) AppLog.w(TAG, "read from $address: ${e.message}")
            } finally {
                closeNow()
            }
        }

        private fun authenticate(hello: JSONObject): Boolean {
            val token = hello.optString("token", "")
            val pin = hello.optString("pin", "")
            val now = SystemClock.elapsedRealtime()
            val tokenOk = prefs.isValidToken(token)
            var pinOk = false
            var blocked = false
            synchronized(this@ControlServer) {
                if (!tokenOk) {
                    if (now < blockedUntilMs) {
                        blocked = true
                    } else {
                        pinOk = pin.isNotEmpty() && pin == prefs.pin
                        if (pinOk) {
                            failedPins = 0
                        } else if (pin.isNotEmpty()) {
                            failedPins++
                            if (failedPins >= 5) {
                                blockedUntilMs = now + 60_000
                                failedPins = 0
                            }
                        }
                    }
                }
            }
            if (!tokenOk && !pinOk) {
                val (code, msg) = when {
                    blocked -> "too_many" to "配对码错误次数太多，请 1 分钟后再试"
                    pin.isEmpty() -> "pin_required" to "需要输入手机上显示的配对码"
                    else -> "auth" to "配对码不正确"
                }
                AppLog.w(TAG, "rejected $address: $code")
                sendJson(JSONObject().put("type", "error").put("code", code).put("message", msg))
                closeLater()
                return false
            }
            val tok = if (tokenOk) token else prefs.newToken()
            authed = true
            val old = current
            current = this
            if (old != null && old !== this) {
                old.sendJson(JSONObject().put("type", "bye").put("message", "另一台电脑连接了这台手机"))
                old.closeLater()
            }
            AppLog.i(TAG, "client $address connected (${if (tokenOk) "token" else "pin"})")
            sendJson(callbacks.welcome().put("type", "welcome").put("token", tok))
            callbacks.onClientConnected(address)
            callbacks.onKeyframeNeeded()
            return true
        }

        private fun pong(ping: JSONObject, recvNs: Long) = JSONObject()
            .put("type", "pong")
            .put("id", ping.opt("id") ?: JSONObject.NULL)
            .put("t0", ping.opt("t0") ?: JSONObject.NULL)
            .put("t1", recvNs)
            .put("t2", System.nanoTime())
            .put("bootMinusMonoNs", SystemClock.elapsedRealtimeNanos() - System.nanoTime())

        private fun writeLoop() {
            try {
                while (true) {
                    var item: ByteArray
                    var more: Boolean
                    synchronized(lock) {
                        while (jsonQ.isEmpty() && videoQ.isEmpty() && !closed) lock.wait(1000)
                        if (closed && jsonQ.isEmpty()) return
                        item = jsonQ.removeFirstOrNull() ?: videoQ.removeFirst().also { videoBytes -= it.size }
                        more = jsonQ.isNotEmpty() || videoQ.isNotEmpty()
                    }
                    output.write(item)
                    if (!more) output.flush()
                }
            } catch (e: Exception) {
                if (!closed) AppLog.w(TAG, "write to $address: ${e.message}")
            } finally {
                closeNow()
            }
        }

        /** Gives the writer a moment to send queued messages, then closes. */
        fun closeLater() {
            thread(isDaemon = true) {
                Thread.sleep(300)
                closeNow()
            }
        }

        fun closeNow() {
            synchronized(lock) {
                if (closed) return
                closed = true
                lock.notifyAll()
            }
            try {
                socket.close()
            } catch (_: Exception) {
            }
            var wasCurrent = false
            synchronized(this@ControlServer) {
                if (current === this) {
                    current = null
                    wasCurrent = true
                }
            }
            if (wasCurrent && authed) {
                AppLog.i(TAG, "client $address disconnected")
                callbacks.onClientDisconnected(address)
            }
        }
    }

    companion object {
        private const val TAG = "Control"

        /** The computer pings every second; without any message for this long the link is dead. */
        private const val READ_TIMEOUT_MS = 15_000

        /** Six queued preview frames at 30 fps. Allow a single large IDR. */
        private const val MAX_VIDEO_FRAMES = 6
        private const val MAX_VIDEO_BACKLOG = 256 * 1024L
    }
}
