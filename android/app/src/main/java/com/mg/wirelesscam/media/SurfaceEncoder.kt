package com.mg.wirelesscam.media

import android.media.MediaCodec
import android.os.Handler
import android.os.HandlerThread
import android.view.Surface

/** Keep partially initialized codecs out of the next session when a driver rejects an option.
 * The caller takes over the surface, codec and callback thread only after start() succeeds.
 */
internal fun startSurfaceEncoder(
    codec: MediaCodec,
    thread: HandlerThread,
    callback: MediaCodec.Callback,
    configure: () -> Unit,
): Surface {
    var surface: Surface? = null
    try {
        thread.start()
        codec.setCallback(callback, Handler(thread.looper))
        configure()
        val input = codec.createInputSurface()
        surface = input
        codec.start()
        return input
    } catch (e: Exception) {
        runCatching { codec.release() }
        runCatching { surface?.release() }
        thread.quitSafely()
        throw e
    }
}
