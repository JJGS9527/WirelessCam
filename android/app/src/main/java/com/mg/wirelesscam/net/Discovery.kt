package com.mg.wirelesscam.net

import android.content.Context
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.net.wifi.WifiManager
import android.os.Build
import com.mg.wirelesscam.core.AppLog
import org.json.JSONObject
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetSocketAddress
import kotlin.concurrent.thread

/**
 * Lets the computer find the phone on the local network:
 * - UDP: a datagram starting with "WCAM_DISCOVER" sent to [port] gets a JSON reply.
 * - mDNS / DNS-SD: service type "_wirelesscam._tcp".
 */
class Discovery(
    private val ctx: Context,
    private val port: Int,
    private val controlPort: Int,
    private val httpPort: Int,
    private val version: String,
    private val pairingHint: String,
) {
    @Volatile
    private var socket: DatagramSocket? = null
    @Volatile
    private var stopped = false
    private var multicastLock: WifiManager.MulticastLock? = null
    private var nsdListener: NsdManager.RegistrationListener? = null

    fun start() {
        try {
            val wifi = ctx.applicationContext.getSystemService(WifiManager::class.java)
            multicastLock = wifi.createMulticastLock("wcam-discovery").apply {
                setReferenceCounted(false)
                acquire()
            }
        } catch (e: Exception) {
            AppLog.w(TAG, "multicast lock", e)
        }
        thread(name = "discovery", isDaemon = true) {
            try {
                DatagramSocket(null).use { s ->
                    socket = s
                    if (stopped) return@thread
                    s.reuseAddress = true
                    s.broadcast = true
                    s.bind(InetSocketAddress(port))
                    val buf = ByteArray(512)
                    val reply = info().toString().toByteArray(Charsets.UTF_8)
                    while (!s.isClosed) {
                        val p = DatagramPacket(buf, buf.size)
                        s.receive(p)
                        val msg = String(p.data, 0, p.length, Charsets.UTF_8)
                        if (msg.startsWith("WCAM_DISCOVER")) {
                            try {
                                s.send(DatagramPacket(reply, reply.size, p.address, p.port))
                            } catch (e: java.io.IOException) {
                                // A route can vanish between receive and reply. Keep listening.
                                if (!stopped) AppLog.w(TAG, "discovery reply unavailable: ${e.message}")
                            }
                        }
                    }
                }
            } catch (e: Exception) {
                if (!stopped) AppLog.w(TAG, "discovery stopped: ${e.message}")
            }
        }
        registerNsd()
    }

    fun info(): JSONObject = JSONObject()
        .put("service", "wirelesscam")
        .put("name", Build.MODEL)
        .put("pairingHint", pairingHint)
        .put("controlPort", controlPort)
        .put("httpPort", httpPort)
        .put("version", version)

    private fun registerNsd() {
        try {
            val nsd = ctx.getSystemService(NsdManager::class.java)
            val si = NsdServiceInfo().apply {
                // The public installation hint also distinguishes two phones of the same model.
                serviceName = "WirelessCam-$pairingHint"
                serviceType = "_wirelesscam._tcp"
                setPort(controlPort)
            }
            val l = object : NsdManager.RegistrationListener {
                override fun onServiceRegistered(info: NsdServiceInfo) {
                    AppLog.i(TAG, "mDNS registered as ${info.serviceName}")
                }

                override fun onRegistrationFailed(info: NsdServiceInfo, errorCode: Int) {
                    AppLog.w(TAG, "mDNS registration failed: $errorCode")
                }

                override fun onServiceUnregistered(info: NsdServiceInfo) {}

                override fun onUnregistrationFailed(info: NsdServiceInfo, errorCode: Int) {}
            }
            nsd.registerService(si, NsdManager.PROTOCOL_DNS_SD, l)
            nsdListener = l
        } catch (e: Exception) {
            AppLog.w(TAG, "mDNS", e)
        }
    }

    fun stop() {
        stopped = true
        try {
            socket?.close()
        } catch (_: Exception) {
        }
        nsdListener?.let {
            try {
                ctx.getSystemService(NsdManager::class.java).unregisterService(it)
            } catch (_: Exception) {
            }
        }
        nsdListener = null
        try {
            multicastLock?.release()
        } catch (_: Exception) {
        }
    }

    companion object {
        private const val TAG = "Discovery"
    }
}
