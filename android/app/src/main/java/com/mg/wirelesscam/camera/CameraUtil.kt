package com.mg.wirelesscam.camera

import android.annotation.SuppressLint
import android.hardware.camera2.CameraCaptureSession
import android.hardware.camera2.CameraDevice
import android.hardware.camera2.CameraManager
import android.hardware.camera2.params.OutputConfiguration
import android.hardware.camera2.params.SessionConfiguration
import android.os.Handler
import kotlinx.coroutines.CompletableDeferred
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withTimeoutOrNull
import java.util.concurrent.Executor
import java.util.concurrent.RejectedExecutionException
import kotlin.coroutines.resume
import kotlin.coroutines.resumeWithException

class CameraException(message: String) : Exception(message)

class HandlerExecutor(private val handler: Handler) : Executor {
    override fun execute(command: Runnable) {
        if (!handler.post(command)) throw RejectedExecutionException("handler is shut down")
    }
}

/** An opened camera device and a way to wait until it is fully closed. */
class OpenedCamera(val id: String, val device: CameraDevice, private val closed: CompletableDeferred<Unit>) {
    /** Set when the device reported an error or was disconnected after opening. */
    @Volatile
    var lost = false

    suspend fun close() {
        try {
            device.close()
        } catch (_: Exception) {
        }
        withTimeoutOrNull(3000) { closed.await() }
    }
}

/**
 * Opens camera [id]. Callbacks run on [handler]. [onLost] is called (on [handler]) when the device
 * fails or is taken away after it was opened.
 */
@SuppressLint("MissingPermission")
suspend fun CameraManager.openCameraDevice(id: String, handler: Handler, onLost: (String) -> Unit): OpenedCamera {
    val closed = CompletableDeferred<Unit>()
    return suspendCancellableCoroutine { cont ->
        val cb = object : CameraDevice.StateCallback() {
            var opened: OpenedCamera? = null

            override fun onOpened(d: CameraDevice) {
                val c = OpenedCamera(id, d, closed)
                opened = c
                if (cont.isActive) cont.resume(c) else d.close()
            }

            override fun onClosed(d: CameraDevice) {
                closed.complete(Unit)
            }

            override fun onDisconnected(d: CameraDevice) {
                d.close()
                if (cont.isActive) {
                    cont.resumeWithException(CameraException("相机被其他应用占用或已断开"))
                } else {
                    opened?.lost = true
                    onLost("相机被其他应用占用或已断开")
                }
            }

            override fun onError(d: CameraDevice, error: Int) {
                d.close()
                val msg = "相机错误（代码 $error）"
                if (cont.isActive) {
                    cont.resumeWithException(CameraException(msg))
                } else {
                    opened?.lost = true
                    onLost(msg)
                }
            }
        }
        try {
            openCamera(id, cb, handler)
        } catch (e: Exception) {
            if (cont.isActive) cont.resumeWithException(e)
        }
    }
}

suspend fun CameraDevice.newSession(outputs: List<OutputConfiguration>, handler: Handler, type: Int): CameraCaptureSession =
    suspendCancellableCoroutine { cont ->
        val cfg = SessionConfiguration(type, outputs, HandlerExecutor(handler), object : CameraCaptureSession.StateCallback() {
            override fun onConfigured(s: CameraCaptureSession) {
                if (cont.isActive) cont.resume(s) else s.close()
            }

            override fun onConfigureFailed(s: CameraCaptureSession) {
                if (cont.isActive) cont.resumeWithException(CameraException("相机不支持当前的输出组合"))
            }
        })
        try {
            createCaptureSession(cfg)
        } catch (e: Exception) {
            if (cont.isActive) cont.resumeWithException(e)
        }
    }
