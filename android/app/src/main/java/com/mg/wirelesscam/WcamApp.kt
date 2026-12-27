package com.mg.wirelesscam

import android.app.Application
import android.app.NotificationChannel
import android.app.NotificationManager
import com.mg.wirelesscam.core.AppLog

class WcamApp : Application() {
    override fun onCreate() {
        super.onCreate()
        AppLog.init(this)
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(
            NotificationChannel(CHANNEL_ID, getString(R.string.channel_name), NotificationManager.IMPORTANCE_LOW),
        )
    }

    companion object {
        const val CHANNEL_ID = "wcam"
    }
}
