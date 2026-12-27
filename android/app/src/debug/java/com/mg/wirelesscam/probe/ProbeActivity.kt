package com.mg.wirelesscam.probe

import android.Manifest
import android.app.Activity
import android.content.pm.PackageManager
import android.os.Bundle
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.WindowManager
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.SupervisorJob
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch
import java.io.File

/**
 * Runs the camera capability probe once and writes report.json, report.txt and sample frames to
 * Android/data/com.mg.wirelesscam/files/probe/.
 *
 * Optional intent extra "suite": "all" (default) or "video" (recording pipeline tests only).
 */
class ProbeActivity : Activity() {
    private val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    private lateinit var logView: TextView
    private lateinit var scroll: ScrollView
    private val previewSurface = CompletableDeferred<Surface>()
    private var started = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        // Small preview surface; only the high-speed test (which needs a real preview stream) uses it.
        val preview = SurfaceView(this)
        preview.holder.setFixedSize(1920, 1080)
        preview.holder.addCallback(object : SurfaceHolder.Callback {
            override fun surfaceCreated(holder: SurfaceHolder) {
                previewSurface.complete(holder.surface)
            }

            override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {}
            override fun surfaceDestroyed(holder: SurfaceHolder) {}
        })
        logView = TextView(this).apply {
            textSize = 11f
            setPadding(24, 24, 24, 48)
            setTextIsSelectable(true)
        }
        scroll = ScrollView(this).apply { addView(logView) }
        val density = resources.displayMetrics.density
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(0, (32 * density).toInt(), 0, 0)
            addView(preview, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, (120 * density).toInt()))
            addView(scroll, LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f))
        }
        setContentView(root)

        val need = arrayOf(Manifest.permission.CAMERA, Manifest.permission.RECORD_AUDIO)
            .filter { checkSelfPermission(it) != PackageManager.PERMISSION_GRANTED }
        if (need.isEmpty()) start() else requestPermissions(need.toTypedArray(), 1)
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        start()
    }

    private fun start() {
        if (started) return
        started = true
        val suite = intent.getStringExtra("suite") ?: "all"
        val dir = File(getExternalFilesDir(null), "probe")
        dir.deleteRecursively()
        dir.mkdirs()
        val report = Report(dir) { s ->
            runOnUiThread {
                logView.append(s + "\n")
                scroll.post { scroll.fullScroll(ScrollView.FOCUS_DOWN) }
            }
        }
        report.line("相机能力检测开始（$suite）。请保持手机不动、后置摄像头对着有光的场景。")
        report.line("输出目录: ${dir.absolutePath}")
        report.root.put("suite", suite)
        scope.launch {
            val probe = CameraProbe(applicationContext, report, previewSurface)
            try {
                probe.runAll(suite)
            } catch (e: CancellationException) {
                throw e
            } catch (e: Throwable) {
                report.error("runAll", e)
            } finally {
                probe.close()
            }
            report.line("PROBE_DONE")
            report.save()
        }
    }

    override fun onDestroy() {
        scope.cancel()
        super.onDestroy()
    }
}
