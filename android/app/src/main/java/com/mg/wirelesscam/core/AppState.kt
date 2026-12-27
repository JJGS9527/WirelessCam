package com.mg.wirelesscam.core

/** What the phone screen shows. Written by the service, read by MainActivity twice a second. */
object AppState {
    @Volatile
    var serviceRunning = false

    @Volatile
    var ipAddress = ""

    @Volatile
    var clientAddress: String? = null

    @Volatile
    var cameraText = "未启动"

    @Volatile
    var minZoom = 1.0

    @Volatile
    var maxZoom = 1.0

    @Volatile
    var cameraSettings: CamSettings? = null

    @Volatile
    var recording = false

    @Volatile
    var recordStartedAtMs = 0L

    @Volatile
    var recordBytes = 0L

    @Volatile
    var lastError: String? = null

    @Volatile
    var lastErrorAtMs = 0L

    fun error(message: String) {
        lastError = message
        lastErrorAtMs = System.currentTimeMillis()
    }
}
