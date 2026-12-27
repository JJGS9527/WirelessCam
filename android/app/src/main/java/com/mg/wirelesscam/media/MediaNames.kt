package com.mg.wirelesscam.media

import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

object MediaNames {
    private val NAME = Regex("[A-Za-z0-9_-][A-Za-z0-9._-]{0,127}")

    fun video(): String = "VID_" + SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(Date()) + ".mp4"

    fun photo(): String = "IMG_" + SimpleDateFormat("yyyyMMdd_HHmmss_SSS", Locale.US).format(Date()) + ".jpg"

    /** Sidecar with the timing data the computer needs to line up its own audio. */
    fun sidecarOf(videoName: String): String = videoName.substringBeforeLast('.') + ".json"

    fun uniqueFile(dir: File, name: String): File {
        var f = File(dir, name)
        var i = 1
        while (f.exists()) {
            f = File(dir, name.substringBeforeLast('.') + "_" + i + "." + name.substringAfterLast('.'))
            i++
        }
        return f
    }

    /** File names the HTTP server accepts: plain names only, no paths. */
    fun isSafeName(name: String): Boolean = NAME.matches(name) && !name.contains("..")
}
