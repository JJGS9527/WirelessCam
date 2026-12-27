package com.mg.wirelesscam.media

import android.graphics.Bitmap
import android.graphics.BitmapRegionDecoder
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.Rect
import android.media.ExifInterface
import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.core.FrameRatio
import java.io.ByteArrayInputStream
import java.io.File
import kotlin.math.ceil
import kotlin.math.max
import kotlin.math.min
import kotlin.math.floor
import kotlin.math.sqrt

/** Reframe when the requested aspect differs from the upright native JPEG.
 * Decode strips instead of allocating two full 40 MP bitmaps. The camera was
 * explicitly asked for sensor coordinates, without a JPEG rotation hint.
 */
object PhotoFraming {
    @Suppress("DEPRECATION")
    fun write(
        data: ByteArray, destination: File, plan: CaptureFraming, aspectW: Int, aspectH: Int,
    ): Pair<Int, Int> {
        require(aspectW > 0 && aspectH > 0)
        val decoder = checkNotNull(BitmapRegionDecoder.newInstance(data, 0, data.size, false))
        try {
            val w = decoder.width
            val h = decoder.height
            val aspect = aspectW.toDouble() / aspectH
            // The JPEG stream may include more area than the preview, e.g. a
            // 4:3 sensor with a 16:9 video snapshot. Match the preview first.
            val viewW = min(w.toDouble(), h * aspect)
            val viewH = min(h.toDouble(), w / aspect)
            val sideways = plan.source % 180 != 0
            val displayW = if (sideways) viewH else viewW
            val displayH = if (sideways) viewW else viewH
            val landscape = plan.output % 180 == 0
            val (longUnit, shortUnit) = FrameRatio.units(plan.ratio, aspectW, aspectH)
            val a = if (landscape) longUnit else shortUnit
            val b = if (landscape) shortUnit else longUnit
            // An integral multiple preserves the exact aspect (JPEG allows odd dimensions).
            // Do not enlarge the cropped area or allocate a second 40 MP bitmap.
            val limit = sqrt(Runtime.getRuntime().maxMemory() / (12.0 * a * b))
            val units = if (plan.contain) max(viewW, viewH) / longUnit
                        else min(displayW / a, displayH / b)
            val factor = max(1, floor(min(units, limit)).toInt())
            val outW = a * factor
            val outH = b * factor
            val scale = if (plan.contain) min(outW / displayW, outH / displayH)
                        else max(outW / displayW, outH / displayH)
            val useW = min(viewW, (if (sideways) outH else outW) / scale)
            val useH = min(viewH, (if (sideways) outW else outH) / scale)
            val left = ((w - useW) / 2).toInt().coerceAtLeast(0)
            val top = ((h - useH) / 2).toInt().coerceAtLeast(0)
            val right = w - left
            val bottom = h - top
            val out = Bitmap.createBitmap(outW, outH, Bitmap.Config.ARGB_8888)
            try {
                val canvas = Canvas(out)
                canvas.drawColor(Color.BLACK)
                canvas.translate(outW * .5f, outH * .5f)
                canvas.scale(if (plan.flip == CamSettings.FLIP_HORIZONTAL) -1f else 1f,
                             if (plan.flip == CamSettings.FLIP_VERTICAL) -1f else 1f)
                canvas.rotate(plan.source.toFloat())
                canvas.scale(scale.toFloat(), scale.toFloat())
                canvas.translate(-w * .5f, -h * .5f)
                val paint = Paint(Paint.FILTER_BITMAP_FLAG)
                val strip = max(128, ceil(3_000_000.0 / (right - left)).toInt())
                for (y in top until bottom step strip) {
                    val rect = Rect(left, y, right, min(y + strip, bottom))
                    val tile = checkNotNull(decoder.decodeRegion(rect, null))
                    try {
                        canvas.drawBitmap(tile, null, rect, paint)
                    } finally {
                        tile.recycle()
                    }
                }
                destination.outputStream().buffered().use { check(out.compress(Bitmap.CompressFormat.JPEG, 96, it)) }
            } finally {
                out.recycle()
            }
            copyAttributes(data, destination)
            return outW to outH
        } finally {
            decoder.recycle()
        }
    }

    private fun copyAttributes(data: ByteArray, destination: File) {
        val source = ExifInterface(ByteArrayInputStream(data))
        val out = ExifInterface(destination.path)
        for (key in listOf(ExifInterface.TAG_MAKE, ExifInterface.TAG_MODEL, ExifInterface.TAG_DATETIME,
                ExifInterface.TAG_DATETIME_ORIGINAL, ExifInterface.TAG_EXPOSURE_TIME, ExifInterface.TAG_F_NUMBER,
                ExifInterface.TAG_FOCAL_LENGTH, ExifInterface.TAG_WHITE_BALANCE, ExifInterface.TAG_ISO_SPEED_RATINGS)) {
            source.getAttribute(key)?.let { out.setAttribute(key, it) }
        }
        out.setAttribute(ExifInterface.TAG_ORIENTATION, ExifInterface.ORIENTATION_NORMAL.toString())
        out.saveAttributes()
    }
}
