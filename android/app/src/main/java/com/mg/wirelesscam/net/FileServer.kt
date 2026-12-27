package com.mg.wirelesscam.net

import com.mg.wirelesscam.core.AppLog
import com.mg.wirelesscam.core.Prefs
import com.mg.wirelesscam.media.MediaNames
import org.json.JSONArray
import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.File
import java.io.InputStream
import java.io.OutputStream
import java.io.RandomAccessFile
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.net.URLDecoder
import java.util.concurrent.Executors
import kotlin.concurrent.thread
import kotlin.math.max
import kotlin.math.min

/**
 * Minimal HTTP/1.1 server for downloading recordings and photos (with Range support, so an
 * interrupted download can resume) and deleting them after the computer has its copy.
 *
 * Every request needs the token from pairing, in the "X-Wcam-Token" header or "?token=".
 *
 * GET /files            JSON list
 * GET|HEAD /files/NAME  file
 * DELETE /files/NAME    delete
 * GET /log              the app's log
 */
class FileServer(
    private val port: Int,
    private val dir: File,
    private val prefs: Prefs,
    private val isBusy: (String) -> Boolean,
    private val onDeleted: (String) -> Unit,
) {
    private val pool = Executors.newFixedThreadPool(4)

    @Volatile
    private var server: ServerSocket? = null

    @Volatile
    private var running = false

    fun start() {
        running = true
        thread(name = "http-accept", isDaemon = true) {
            try {
                val ss = ServerSocket()
                ss.reuseAddress = true
                ss.bind(InetSocketAddress(port))
                server = ss
                AppLog.i(TAG, "listening on port $port")
                while (running) {
                    val s = try {
                        ss.accept()
                    } catch (e: Exception) {
                        if (running) AppLog.w(TAG, "accept: ${e.message}")
                        break
                    }
                    pool.execute { handle(s) }
                }
            } catch (e: Exception) {
                AppLog.e(TAG, "file server stopped", e)
            }
        }
    }

    fun stop() {
        running = false
        try {
            server?.close()
        } catch (_: Exception) {
        }
        pool.shutdownNow()
    }

    private fun handle(socket: Socket) {
        socket.use { s ->
            try {
                s.soTimeout = 30_000
                s.sendBufferSize = 1024 * 1024
                val input = BufferedInputStream(s.getInputStream())
                val out = BufferedOutputStream(s.getOutputStream(), 256 * 1024)
                val requestLine = readLine(input) ?: return
                val parts = requestLine.split(' ')
                if (parts.size < 2) return text(out, 400, "bad request")
                val method = parts[0]
                val target = parts[1]
                val headers = HashMap<String, String>()
                while (true) {
                    val h = readLine(input) ?: break
                    if (h.isEmpty()) break
                    val i = h.indexOf(':')
                    if (i > 0) headers[h.substring(0, i).trim().lowercase()] = h.substring(i + 1).trim()
                }
                val path = target.substringBefore('?')
                val query = target.substringAfter('?', "")
                val token = headers["x-wcam-token"] ?: queryParam(query, "token")
                if (!prefs.isValidToken(token)) return text(out, 401, "unauthorized")

                when {
                    path == "/files" && method == "GET" -> list(out)
                    path.startsWith("/files/") -> {
                        val name = URLDecoder.decode(path.removePrefix("/files/"), "UTF-8")
                        if (!MediaNames.isSafeName(name)) return text(out, 400, "bad file name")
                        val f = File(dir, name)
                        when (method) {
                            "GET", "HEAD" -> serve(out, f, headers["range"], method == "HEAD", isBusy(name))
                            "DELETE" -> delete(out, f, isBusy(name))
                            else -> text(out, 405, "method not allowed")
                        }
                    }
                    path == "/log" && method == "GET" -> log(out)
                    else -> text(out, 404, "not found")
                }
            } catch (e: Exception) {
                AppLog.w(TAG, "request failed: ${e.message}")
            }
        }
    }

    private fun list(out: OutputStream) {
        val arr = JSONArray()
        dir.listFiles()?.filter { it.isFile }?.sortedBy { it.name }?.forEach { f ->
            arr.put(JSONObject().put("name", f.name).put("size", f.length()).put("modified", f.lastModified()).put("busy", isBusy(f.name)))
        }
        bytes(out, 200, "application/json; charset=utf-8", JSONObject().put("files", arr).toString().toByteArray())
    }

    private fun serve(out: OutputStream, f: File, range: String?, head: Boolean, busy: Boolean) {
        if (!f.isFile) return text(out, 404, "not found")
        if (busy) return text(out, 409, "file is still being recorded")
        val len = f.length()
        var start = 0L
        var end = len - 1
        var partial = false
        if (range != null) {
            val m = Regex("bytes=(\\d*)-(\\d*)").matchEntire(range.trim())
            if (m != null) {
                val a = m.groupValues[1]
                val b = m.groupValues[2]
                if (a.isNotEmpty()) {
                    start = a.toLong()
                    if (b.isNotEmpty()) end = min(b.toLong(), len - 1)
                } else if (b.isNotEmpty()) {
                    start = max(0L, len - b.toLong())
                }
                partial = true
            }
        }
        if (len > 0 && (start > end || start >= len)) {
            val h = "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */$len\r\nContent-Length: 0\r\nConnection: close\r\n\r\n"
            out.write(h.toByteArray())
            out.flush()
            return
        }
        val count = if (len == 0L) 0L else end - start + 1
        val sb = StringBuilder()
        sb.append(if (partial) "HTTP/1.1 206 Partial Content\r\n" else "HTTP/1.1 200 OK\r\n")
        sb.append("Content-Type: ").append(contentType(f.name)).append("\r\n")
        sb.append("Content-Length: ").append(count).append("\r\n")
        sb.append("Accept-Ranges: bytes\r\n")
        if (partial) sb.append("Content-Range: bytes ").append(start).append('-').append(end).append('/').append(len).append("\r\n")
        sb.append("Connection: close\r\n\r\n")
        out.write(sb.toString().toByteArray())
        if (!head && count > 0) {
            RandomAccessFile(f, "r").use { raf ->
                raf.seek(start)
                val buf = ByteArray(256 * 1024)
                var left = count
                while (left > 0) {
                    val n = raf.read(buf, 0, min(buf.size.toLong(), left).toInt())
                    if (n <= 0) break
                    out.write(buf, 0, n)
                    left -= n
                }
            }
        }
        out.flush()
    }

    private fun delete(out: OutputStream, f: File, busy: Boolean) {
        if (busy) return text(out, 409, "file is still being recorded")
        if (!f.exists()) return text(out, 404, "not found")
        if (!f.delete()) return text(out, 500, "delete failed")
        AppLog.i(TAG, "deleted ${f.name}")
        onDeleted(f.name)
        bytes(out, 200, "application/json; charset=utf-8", JSONObject().put("deleted", f.name).toString().toByteArray())
    }

    private fun log(out: OutputStream) {
        val parts = listOfNotNull(AppLog.previousFile(), AppLog.currentFile()).filter { it.isFile }
        val data = parts.fold(ByteArray(0)) { acc, f -> acc + f.readBytes() }
        bytes(out, 200, "text/plain; charset=utf-8", data)
    }

    private fun text(out: OutputStream, code: Int, msg: String) = bytes(out, code, "text/plain; charset=utf-8", msg.toByteArray())

    private fun bytes(out: OutputStream, code: Int, type: String, body: ByteArray) {
        val reason = when (code) {
            200 -> "OK"
            400 -> "Bad Request"
            401 -> "Unauthorized"
            404 -> "Not Found"
            405 -> "Method Not Allowed"
            409 -> "Conflict"
            else -> "Error"
        }
        val h = "HTTP/1.1 $code $reason\r\nContent-Type: $type\r\nContent-Length: ${body.size}\r\nConnection: close\r\n\r\n"
        out.write(h.toByteArray())
        out.write(body)
        out.flush()
    }

    private fun contentType(name: String) = when (name.substringAfterLast('.').lowercase()) {
        "mp4" -> "video/mp4"
        "jpg", "jpeg" -> "image/jpeg"
        "json" -> "application/json"
        else -> "application/octet-stream"
    }

    private fun queryParam(query: String, key: String): String? = query.split('&').firstOrNull { it.startsWith("$key=") }
        ?.substringAfter('=')?.let { URLDecoder.decode(it, "UTF-8") }

    /** Reads one CRLF-terminated header line (at most 8 KB). */
    private fun readLine(input: InputStream): String? {
        val sb = StringBuilder()
        while (sb.length < 8192) {
            val c = input.read()
            if (c < 0) return if (sb.isEmpty()) null else sb.toString()
            if (c == '\n'.code) return sb.toString().trimEnd('\r')
            sb.append(c.toChar())
        }
        return null
    }

    companion object {
        private const val TAG = "Files"
    }
}
