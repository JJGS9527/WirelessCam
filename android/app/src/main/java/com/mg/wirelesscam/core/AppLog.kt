package com.mg.wirelesscam.core

import android.content.Context
import android.util.Log
import java.io.File
import java.io.FileOutputStream
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * Small file logger. This phone filters ordinary app logs out of logcat, so the app keeps its own
 * log in files/logs/app.log (rotated at 2 MB). The PC can fetch it over HTTP (GET /log).
 */
object AppLog {
    private const val MAX_BYTES = 2_000_000L
    private val lock = Any()
    private val fmt = SimpleDateFormat("MM-dd HH:mm:ss.SSS", Locale.US)
    private var file: File? = null

    fun init(ctx: Context) {
        val dir = File(ctx.filesDir, "logs").apply { mkdirs() }
        file = File(dir, "app.log")
    }

    fun i(tag: String, msg: String) = write('I', tag, msg, null)

    fun w(tag: String, msg: String, t: Throwable? = null) = write('W', tag, msg, t)

    fun e(tag: String, msg: String, t: Throwable? = null) = write('E', tag, msg, t)

    fun currentFile(): File? = file

    fun previousFile(): File? = file?.let { File(it.parentFile, "app.log.1") }

    private fun write(level: Char, tag: String, msg: String, t: Throwable?) {
        when (level) {
            'E' -> Log.e(tag, msg, t)
            'W' -> Log.w(tag, msg, t)
            else -> Log.i(tag, msg)
        }
        synchronized(lock) {
            val f = file ?: return
            val line = buildString {
                append(fmt.format(Date())).append(' ').append(level).append('/').append(tag).append(": ").append(msg)
                if (t != null) append('\n').append(Log.getStackTraceString(t))
                append('\n')
            }
            try {
                if (f.length() > MAX_BYTES) {
                    val old = File(f.parentFile, "app.log.1")
                    old.delete()
                    f.renameTo(old)
                }
                FileOutputStream(f, true).use { it.write(line.toByteArray()) }
            } catch (_: Exception) {
            }
        }
    }
}
