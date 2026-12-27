package com.mg.wirelesscam

import android.content.Context
import android.graphics.*
import android.media.ExifInterface
import android.media.ImageReader
import android.opengl.GLES20
import android.os.SystemClock
import com.mg.wirelesscam.core.CamSettings
import com.mg.wirelesscam.media.CaptureFraming
import com.mg.wirelesscam.media.GlRelay
import com.mg.wirelesscam.media.PhotoFraming
import java.io.ByteArrayOutputStream
import java.io.File
import java.nio.ByteBuffer
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import kotlin.math.abs

/** Uses only a synthetic, asymmetric chart. The sensor, mic and user's media stay untouched. */
internal class FramingChecks(private val context: Context) {
    private val colors = intArrayOf(Color.RED, Color.GREEN, Color.BLUE, Color.YELLOW)
    private val samples = listOf(.06, .405, .595, .94)

    private fun paint(canvas: Canvas) {
        val w = canvas.width / 2f
        val h = canvas.height / 2f
        for ((i,color) in colors.withIndex()) {
            val l = (i % 2) * w
            val t = (i / 2) * h
            canvas.drawRect(l,t,l+w,t+h,Paint().also { it.color = color })
        }
    }

    // Oracle in upright display space, independent of clip-space and focus code.
    private fun expected(plan: CaptureFraming, u: Double, v: Double): Int {
        if (plan.contain) {
            val source = if (plan.source % 180 == 0) 16.0/9 else 9.0/16
            val screen = when (plan.ratio) {
                "1:1" -> 1.0
                "4:3" -> 4.0/3
                "3:4" -> 3.0/4
                else -> if (plan.output % 180 == 0) 16.0/9 else 9.0/16
            }
            if (abs(u-.5)*2 > source/screen || abs(v-.5)*2 > screen/source) return Color.BLACK
        }
        val right = (u > .5) xor (plan.flip == "horizontal")
        val down = (v > .5) xor (plan.flip == "vertical")
        val index = (if (right) 1 else 0) + (if (down) 2 else 0)
        val order = when (plan.source) {
            90 -> intArrayOf(2,0,3,1)
            180 -> intArrayOf(3,2,1,0)
            270 -> intArrayOf(1,3,0,2)
            else -> intArrayOf(0,1,2,3)
        }
        return colors[order[index]]
    }

    private fun assertColor(label: String, actual: Int, expected: Int) {
        for (shift in 0..16 step 8) {
            check(abs(((actual shr shift) and 255) - ((expected shr shift) and 255)) < 30) {
                "$label color=0x" + Integer.toHexString(actual) + " expected=0x" + Integer.toHexString(expected)
            }
        }
    }

    private fun jpeg(plan: CaptureFraming, data: ByteArray) {
        val file = File.createTempFile("frame-", ".jpg", context.cacheDir)
        try {
            val size = PhotoFraming.write(data, file, plan, 16, 9)
            val image = checkNotNull(BitmapFactory.decodeFile(file.path))
            try {
                check(size == (image.width to image.height))
                val (w,h) = when (plan.ratio) {
                    "1:1" -> 1 to 1
                    "4:3" -> 4 to 3
                    "3:4" -> 3 to 4
                    else -> if (plan.output % 180 == 0) 16 to 9 else 9 to 16
                }
                check(image.width*h == image.height*w) { "Incorrect $w x $h JPEG" }
                check(ExifInterface(file.path).getAttributeInt(ExifInterface.TAG_ORIENTATION,0) == ExifInterface.ORIENTATION_NORMAL)
                for (x in samples) for (y in samples) {
                    val actual = image.getPixel((x*image.width).toInt(),(y*image.height).toInt())
                    assertColor("jpeg $plan $x $y", actual, expected(plan,x,y))
                }
            } finally { image.recycle() }
        } finally { file.delete() }
    }

    fun run(): String {
        val wide = checkShape(320, listOf("native" to "landscape", "native" to "portrait", "native" to "auto"))
        val standard = checkShape(240, listOf("4:3" to "landscape", "3:4" to "portrait"))
        val square = checkShape(180, listOf("1:1" to "landscape"))
        val total = wide.first + standard.first + square.first
        val jpg = wide.second + standard.second + square.second
        return "PASS framing surfaces=$total photos=$jpg colors=" + (total + jpg)*16
    }

    private fun checkShape(width: Int, options: List<Pair<String,String>>): Pair<Int,Int> {
        val bm = Bitmap.createBitmap(640,360, Bitmap.Config.ARGB_8888)
        paint(Canvas(bm))
        val jpeg = ByteArrayOutputStream().also { bm.compress(Bitmap.CompressFormat.JPEG, 98, it) }.toByteArray()
        bm.recycle()
        val a = ImageReader.newInstance(width,180,PixelFormat.RGBA_8888,3)
        val b = ImageReader.newInstance(width/2,90,PixelFormat.RGBA_8888,3)
        val record = GlRelay.Target(a.surface,width,180,0,monotonic = true)
        val preview = GlRelay.Target(b.surface,width/2,90,0)
        val draws = LinkedBlockingQueue<Pair<GlRelay.Target,ByteBuffer>>()
        var relay: GlRelay? = null
        var inspected = 0
        var photos = 0
        try {
            val gl = GlRelay(320,180,listOf(record,preview)) { target ->
                val buf = ByteBuffer.allocateDirect(target.width * target.height * 4)
                GLES20.glReadPixels(0,0,target.width,target.height,GLES20.GL_RGBA,GLES20.GL_UNSIGNED_BYTE,buf)
                check(GLES20.glGetError() == GLES20.GL_NO_ERROR)
                draws.add(target to buf)
            }
            relay = gl
            for (source in 0..270 step 90) for ((ratio,mode) in options)
            for (fit in listOf("fill","fit")) for (flip in listOf("none","horizontal","vertical")) {
                val plan = CaptureFraming(source,mode,fit,flip,ratio)
                gl.framing = plan
                gl.beauty = if (flip == "vertical") CamSettings(beautyEnabled = true,
                    beautyBright = 0, beautySmooth = 0, beautyRosy = 0) else null
                val canvas = gl.inputSurface.lockHardwareCanvas()
                try { paint(canvas) } finally { gl.inputSurface.unlockCanvasAndPost(canvas) }
                repeat(2) {
                    val (target,buf) = checkNotNull(draws.poll(6, TimeUnit.SECONDS)) { "EGL stalled " + gl.error }
                    val reader = if (target === record) a else b
                    val end = SystemClock.elapsedRealtime() + 4000
                    while (true) {
                        val frame = reader.acquireNextImage()
                        if (frame != null) { frame.close(); break }
                        check(SystemClock.elapsedRealtime() < end) { "No output " + gl.error }
                        SystemClock.sleep(2)
                    }
                    for (x in samples) for (y in samples) {
                        val (u,v) = when (plan.output) {
                            90 -> y to 1-x
                            180 -> 1-x to 1-y
                            270 -> 1-y to x
                            else -> x to y
                        }
                        val off = 4 * ((target.height-1-(v*target.height).toInt())*target.width + (u*target.width).toInt())
                        fun ch(i: Int) = buf.get(off+i).toInt() and 255
                        assertColor("GL $plan $x $y w=" + target.width, Color.rgb(ch(0),ch(1),ch(2)), expected(plan,x,y))
                    }
                    inspected++
                }
                if (plan.cross || ratio != "native") {
                    jpeg(plan, jpeg)
                    photos++
                }
            }
            check(record.drawn.get() == preview.drawn.get())
            return inspected to photos
        } finally {
            relay?.release()
            a.close()
            b.close()
        }
    }
}
