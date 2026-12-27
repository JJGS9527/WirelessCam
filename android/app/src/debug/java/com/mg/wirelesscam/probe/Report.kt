package com.mg.wirelesscam.probe

import android.util.Log
import org.json.JSONArray
import org.json.JSONObject
import java.io.File

/** Collects probe results as JSON plus a human-readable log, and writes both to [dir]. */
class Report(val dir: File, private val sink: (String) -> Unit) {
    val root = JSONObject()
    private val text = StringBuilder()

    @Synchronized
    fun line(s: String) {
        Log.i(TAG, s)
        text.append(s).append('\n')
        sink(s)
    }

    @Synchronized
    fun obj(name: String): JSONObject =
        root.optJSONObject(name) ?: JSONObject().also { root.put(name, it) }

    @Synchronized
    fun arr(name: String): JSONArray =
        root.optJSONArray(name) ?: JSONArray().also { root.put(name, it) }

    fun error(where: String, e: Throwable) {
        line("!! $where: ${e.javaClass.simpleName}: ${e.message}")
        synchronized(this) {
            arr("errors").put(JSONObject().put("where", where).put("error", e.stackTraceToString().take(1500)))
        }
    }

    @Synchronized
    fun save() {
        dir.mkdirs()
        File(dir, "report.json").writeText(root.toString(2))
        File(dir, "report.txt").writeText(text.toString())
    }

    companion object {
        const val TAG = "Probe"
    }
}
