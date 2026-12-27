package com.mg.wirelesscam.media

import android.content.res.AssetManager
import android.graphics.SurfaceTexture
import android.opengl.EGL14
import android.opengl.EGLConfig
import android.opengl.EGLContext
import android.opengl.EGLDisplay
import android.opengl.EGLExt
import android.opengl.EGLSurface
import android.opengl.GLES11Ext
import android.opengl.GLES20
import android.os.Handler
import android.os.HandlerThread
import android.os.SystemClock
import android.view.Surface
import com.mg.wirelesscam.core.AppLog
import com.mg.wirelesscam.core.CamSettings
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.FloatBuffer
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong

/**
 * Receives camera frames on a SurfaceTexture (to the camera this is an ordinary GPU preview stream)
 * and redraws each frame into one or more [Target]s, for example video encoders' input surfaces,
 * keeping the camera timestamp. Every target can be mirrored ([Target.flip]) and skip frames
 * ([Target] maxFps); the picture is drawn the way the sensor delivers it (see
 * [TexMatrix.withoutOrientation]).
 */
class GlRelay(
    private val inW: Int,
    private val inH: Int,
    val targets: List<Target>,
    initialBeauty: CamSettings? = null,
    private val faceAssets: AssetManager? = null,
    /** Optional clock for synthetic face analysis. Never changes encoder or presentation timestamps. */
    private val analysisTimeNs: (() -> Long)? = null,
    /** Optional diagnostic on the EGL thread, before a surface is swapped. */
    private val inspectDraw: ((Target) -> Unit)? = null,
) {
    /** The camera thread replaces this immutable snapshot between frames. */
    @Volatile var beauty: CamSettings? = initialBeauty

    @Volatile var framing = CaptureFraming()
    @Volatile var faceStatus: String = "off"
        private set
    @Volatile var faceInferenceMs: Int = 0
        private set

    class Target(
        val surface: Surface,
        val width: Int,
        val height: Int,
        /** Target cadence (0: keep every recording frame). */
        maxFps: Int,
        /** A video encoder that needs CLOCK_MONOTONIC timestamps (the recorder); the camera stamps BOOTTIME. */
        val monotonic: Boolean = false,
        enabled: Boolean = true,
    ) {
        /** Whether frames are drawn into this target. */
        @Volatile
        var enabled = enabled

        /** [TexMatrix.FLIP_NONE], [TexMatrix.FLIP_S] or [TexMatrix.FLIP_T]: mirror of the picture drawn here. */
        @Volatile
        var flip = TexMatrix.FLIP_NONE

        private var cachedFrame: CaptureFraming? = null
        private var projection: CaptureFraming.Projection? = null
        internal fun projection(frame: CaptureFraming, w: Int, h: Int): CaptureFraming.Projection {
            if (cachedFrame != frame) {
                projection = frame.projection(w, h, width, height)
                cachedFrame = frame
            }
            return checkNotNull(projection)
        }
        internal val cadence = FrameCadence(maxFps)
        internal var eglSurface: EGLSurface = EGL14.EGL_NO_SURFACE
        val drawn = AtomicLong()
    }

    private val thread = HandlerThread("gl-relay").apply { start() }
    private val handler = Handler(thread.looper)
    private var display: EGLDisplay = EGL14.EGL_NO_DISPLAY
    private var context: EGLContext = EGL14.EGL_NO_CONTEXT
    private var texId = 0
    private lateinit var config: EGLConfig
    private var tracker: FaceTracker? = null
    private var trackerFailed = false

    private class Program(
        val id: Int, val aPos: Int, val aTex: Int, val uMatrix: Int,
        val uOffset: Int, val uBeauty: Int, val uFilter: Int, val uMirror: Int, val uFrame: Int,
    )

    private lateinit var plain: Program
    private lateinit var filtered: Program
    private var skin: Program? = null
    private lateinit var st: SurfaceTexture
    lateinit var inputSurface: Surface
        private set
    private val texMatrix = FloatArray(16)
    private val quad: FloatBuffer = floats(-1f, -1f, 0f, 0f, 1f, -1f, 1f, 0f, -1f, 1f, 0f, 1f, 1f, 1f, 1f, 1f)
    private var loggedMatrix = false

    val received = AtomicLong()

    @Volatile
    var error: String? = null

    init {
        require(targets.isNotEmpty()) { "GlRelay needs a target" }
        val latch = CountDownLatch(1)
        handler.post {
            try {
                setup(inW, inH)
            } catch (e: Throwable) {
                error = e.toString()
            } finally {
                latch.countDown()
            }
        }
        latch.await()
        error?.let {
            release()
            throw IllegalStateException("GlRelay setup failed: $it")
        }
    }

    private fun setup(inW: Int, inH: Int) {
        display = EGL14.eglGetDisplay(EGL14.EGL_DEFAULT_DISPLAY)
        val ver = IntArray(2)
        check(EGL14.eglInitialize(display, ver, 0, ver, 1)) { "eglInitialize failed" }
        val attribs = intArrayOf(
            EGL14.EGL_RED_SIZE, 8,
            EGL14.EGL_GREEN_SIZE, 8,
            EGL14.EGL_BLUE_SIZE, 8,
            EGL14.EGL_ALPHA_SIZE, 8,
            EGL14.EGL_RENDERABLE_TYPE, EGL14.EGL_OPENGL_ES2_BIT,
            EGL_RECORDABLE_ANDROID, 1,
            EGL14.EGL_NONE,
        )
        val configs = arrayOfNulls<EGLConfig>(1)
        val num = IntArray(1)
        check(EGL14.eglChooseConfig(display, attribs, 0, configs, 0, 1, num, 0) && num[0] > 0) { "eglChooseConfig failed" }
        config = configs[0]!!
        context = EGL14.eglCreateContext(
            display, config, EGL14.EGL_NO_CONTEXT,
            intArrayOf(EGL14.EGL_CONTEXT_CLIENT_VERSION, 2, EGL14.EGL_NONE), 0,
        )
        check(context != EGL14.EGL_NO_CONTEXT) { "eglCreateContext failed" }
        for (t in targets) {
            t.eglSurface = EGL14.eglCreateWindowSurface(display, config, t.surface, intArrayOf(EGL14.EGL_NONE), 0)
            check(t.eglSurface != EGL14.EGL_NO_SURFACE) { "eglCreateWindowSurface failed: 0x${Integer.toHexString(EGL14.eglGetError())}" }
        }
        check(EGL14.eglMakeCurrent(display, targets[0].eglSurface, targets[0].eglSurface, context)) { "eglMakeCurrent failed" }

        plain = program(FS_PLAIN)
        filtered = program(FS_FILTERED)
        if (beauty != null) skin = program(FS_BEAUTY)

        val tex = IntArray(1)
        GLES20.glGenTextures(1, tex, 0)
        texId = tex[0]
        GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, texId)
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MIN_FILTER, GLES20.GL_LINEAR)
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_MAG_FILTER, GLES20.GL_LINEAR)
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_WRAP_S, GLES20.GL_CLAMP_TO_EDGE)
        GLES20.glTexParameteri(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, GLES20.GL_TEXTURE_WRAP_T, GLES20.GL_CLAMP_TO_EDGE)

        st = SurfaceTexture(texId)
        st.setDefaultBufferSize(inW, inH)
        st.setOnFrameAvailableListener({ onFrame() }, handler)
        inputSurface = Surface(st)
    }

    private fun startTracker() {
        var created: FaceTracker? = null
        try {
            created = FaceTracker(checkNotNull(faceAssets), inW, inH)
            val t = created.surface
            t.eglSurface = EGL14.eglCreateWindowSurface(display, config, t.surface, intArrayOf(EGL14.EGL_NONE), 0)
            check(t.eglSurface != EGL14.EGL_NO_SURFACE) { "No EGL analysis surface" }
            tracker = created
        } catch (e: Throwable) {
            trackerFailed = true
            created?.close()
            AppLog.w(TAG, "Skipping face geometry", e)
        }
    }

    private fun onFrame() {
        try {
            st.updateTexImage()
            received.incrementAndGet()
            val ts = st.timestamp
            st.getTransformMatrix(texMatrix)
            val upright = TexMatrix.withoutOrientation(texMatrix)
            if (!loggedMatrix) {
                loggedMatrix = true
                AppLog.i(
                    TAG,
                    "buffer transform ${if (TexMatrix.swapsAxes(texMatrix)) "turns the picture" else "keeps the axes"}; " +
                        "matrix ${texMatrix.joinToString(",") { "%.3f".format(it) }}",
                )
            }
            val levels = beauty
            val active = levels?.shapeActive == true
            if (active && tracker == null && !trackerFailed) startTracker()
            val face = tracker
            val now = analysisTimeNs?.invoke() ?: System.nanoTime()
            val frame = framing
            val grid = face?.mesh(levels, frame.source, now)
            faceStatus = if (active) face?.status ?: "unavailable" else "off"
            faceInferenceMs = face?.inferenceMs ?: 0
            for (t in targets) {
                if (!t.enabled || !t.cadence.accept(ts)) continue
                draw(t, upright, ts, levels, grid, t.projection(frame, inW, inH))
            }
            // Track an unmodified, unmirrored image after serving the encoders.
            if (active) face?.offer(now) { draw(it, upright, ts, null, null, null) }
        } catch (e: Throwable) {
            error = e.toString()
        }
    }

    private fun program(fs: String): Program {
        val id = buildProgram(VS, fs)
        return Program(
            id,
            GLES20.glGetAttribLocation(id, "aPos"),
            GLES20.glGetAttribLocation(id, "aTex"),
            GLES20.glGetUniformLocation(id, "uTexMatrix"),
            GLES20.glGetUniformLocation(id, "uOffset"),
            GLES20.glGetUniformLocation(id, "uBeauty"),
            GLES20.glGetUniformLocation(id, "uFilter"),
            GLES20.glGetUniformLocation(id, "uMirror"),
            GLES20.glGetUniformLocation(id, "uFrame"),
        )
    }

    private fun draw(
        t: Target, matrix: FloatArray, ts: Long, levels: CamSettings?, grid: FaceGrid?,
        framing: CaptureFraming.Projection?,
    ): Boolean {
        if (!EGL14.eglMakeCurrent(display, t.eglSurface, t.eglSurface, context)) return false
        GLES20.glViewport(0, 0, t.width, t.height)
        // Shrinking a lot (4K to the 720p preview) with one bilinear lookup flickers on fine
        // detail; four lookups spread over the area of one output pixel act as a box filter.
        // Clear both bars on every swap. Never reuse old image or sensor data there.
        if (framing?.bars == true) {
            GLES20.glClearColor(0f, 0f, 0f, 1f)
            GLES20.glClear(GLES20.GL_COLOR_BUFFER_BIT)
        }
        val shrink = if (framing == null) maxOf(inW.toFloat() / t.width, inH.toFloat() / t.height)
            else ((if (framing.swap) inH else inW) / (t.width * framing.sx)).toFloat()
        val effect = levels?.takeIf { it.beautyActive && it.beautySmooth + it.beautyBright + it.beautyRosy > 0 }
        val p = if (effect != null) checkNotNull(skin) else if (shrink >= 1.4f) filtered else plain
        GLES20.glUseProgram(p.id)
        if (p.uFilter >= 0) {
            val footprint = if (shrink >= 1.4f) 0.25f * shrink else 0f
            GLES20.glUniform2f(p.uFilter, footprint / inW, footprint / inH)
        }
        if (effect != null) {
            // The same neighbourhood in the original sensor image for both outputs.
            val radius = (minOf(inW, inH) / 800f).coerceIn(0.85f, 3.0f)
            GLES20.glUniform2f(p.uOffset, radius / inW, radius / inH)
            GLES20.glUniform3f(p.uBeauty, effect.beautySmooth / 100f, effect.beautyBright / 100f, effect.beautyRosy / 100f)
        }
        GLES20.glActiveTexture(GLES20.GL_TEXTURE0)
        GLES20.glBindTexture(GLES11Ext.GL_TEXTURE_EXTERNAL_OES, texId)
        val points = grid?.vertices ?: quad
        points.position(0)
        GLES20.glVertexAttribPointer(p.aPos, 2, GLES20.GL_FLOAT, false, 16, points)
        GLES20.glEnableVertexAttribArray(p.aPos)
        points.position(2)
        GLES20.glVertexAttribPointer(p.aTex, 2, GLES20.GL_FLOAT, false, 16, points)
        GLES20.glEnableVertexAttribArray(p.aTex)
        GLES20.glUniformMatrix4fv(p.uMatrix, 1, false, matrix, 0)
        // Mirror the output positions, keeping the input mesh in sensor coordinates.
        if (framing == null) GLES20.glUniform4f(p.uFrame, 1f, 0f, 0f, 1f)
        else GLES20.glUniform4f(p.uFrame, framing.xx, framing.xy, framing.yx, framing.yy)
        val flip = if (t.flip != TexMatrix.FLIP_NONE) t.flip else framing?.flipAxis ?: TexMatrix.FLIP_NONE
        GLES20.glUniform2f(p.uMirror, if (flip == TexMatrix.FLIP_S) -1f else 1f, if (flip == TexMatrix.FLIP_T) -1f else 1f)
        if (grid == null) {
            GLES20.glDrawArrays(GLES20.GL_TRIANGLE_STRIP, 0, 4)
        } else {
            grid.indices.position(0)
            GLES20.glDrawElements(GLES20.GL_TRIANGLES, grid.indices.capacity(), GLES20.GL_UNSIGNED_SHORT, grid.indices)
        }
        if (t === tracker?.surface) tracker?.beforeSwap() else inspectDraw?.invoke(t)
        // BOOTTIME -> MONOTONIC: the two clocks differ only by the time spent in deep sleep.
        val pts = if (t.monotonic) ts - (SystemClock.elapsedRealtimeNanos() - System.nanoTime()) else ts
        EGLExt.eglPresentationTimeANDROID(display, t.eglSurface, pts)
        if (!EGL14.eglSwapBuffers(display, t.eglSurface)) return false
        t.drawn.incrementAndGet()
        return true
    }

    fun release() {
        val latch = CountDownLatch(1)
        handler.post {
            try {
                if (::st.isInitialized) {
                    st.setOnFrameAvailableListener(null)
                    st.release()
                }
                if (::inputSurface.isInitialized) inputSurface.release()
                if (display != EGL14.EGL_NO_DISPLAY) {
                    EGL14.eglMakeCurrent(display, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_SURFACE, EGL14.EGL_NO_CONTEXT)
                    for (t in targets + listOfNotNull(tracker?.surface)) {
                        if (t.eglSurface != EGL14.EGL_NO_SURFACE) EGL14.eglDestroySurface(display, t.eglSurface)
                        t.eglSurface = EGL14.EGL_NO_SURFACE
                    }
                    if (context != EGL14.EGL_NO_CONTEXT) EGL14.eglDestroyContext(display, context)
                    EGL14.eglReleaseThread()
                    EGL14.eglTerminate(display)
                }
            } catch (_: Throwable) {
            } finally {
                tracker?.close()
                tracker = null
                display = EGL14.EGL_NO_DISPLAY
                latch.countDown()
            }
        }
        latch.await(2, TimeUnit.SECONDS)
        thread.quitSafely()
    }

    companion object {
        private const val TAG = "GlRelay"
        private const val EGL_RECORDABLE_ANDROID = 0x3142

        private val VS = """
            attribute vec4 aPos;
            attribute vec4 aTex;
            uniform mat4 uTexMatrix;
            uniform vec2 uMirror;
            uniform vec4 uFrame;
            varying vec2 vTex;
            void main() {
                vec2 framed = vec2(dot(uFrame.xy, aPos.xy), dot(uFrame.zw, aPos.xy));
                gl_Position = vec4(framed * uMirror, 0.0, 1.0);
                vTex = (uTexMatrix * aTex).xy;
            }
        """.trimIndent()

        // High precision for texture coordinates: half floats cannot address every pixel of a 4K picture.
        private const val FS_HEAD = """
            #extension GL_OES_EGL_image_external : require
            #ifdef GL_FRAGMENT_PRECISION_HIGH
            precision highp float;
            #else
            precision mediump float;
            #endif
            varying vec2 vTex;
            uniform samplerExternalOES sTex;
        """

        private val FS_PLAIN = (
            FS_HEAD + """
            void main() {
                gl_FragColor = texture2D(sTex, vTex);
            }
            """
            ).trimIndent()

        // Also filter the background in the beauty preview. A single sample would
        // make fine lines shimmer when the preview is much smaller than the camera.
        private const val FS_BOX = """
            uniform vec2 uFilter;
            vec4 sampleBox() {
                vec2 a = uFilter;
                vec2 b = vec2(uFilter.x, -uFilter.y);
                return 0.25 * (texture2D(sTex, vTex + a) + texture2D(sTex, vTex - a) +
                               texture2D(sTex, vTex + b) + texture2D(sTex, vTex - b));
            }
        """

        private val FS_FILTERED = (
            FS_HEAD + FS_BOX + """
            void main() {
                gl_FragColor = sampleBox();
            }
            """
            ).trimIndent()

        // Work in display RGB. A feathered skin-tone mask leaves cool hues,
        // near-neutrals and highlights alone. Bilateral weights preserve
        // strong edges without a second full-resolution rendering pass.
        private val FS_BEAUTY = (
            FS_HEAD + FS_BOX + """
            uniform vec2 uOffset;
            uniform vec3 uBeauty;
            const vec3 luma = vec3(0.299, 0.587, 0.114);
            vec4 tap(vec3 center, vec2 uv) {
                vec3 c = texture2D(sTex, uv).rgb;
                vec3 d = c - center;
                float w = 1.0 - smoothstep(0.004, 0.055, dot(d,d));
                return vec4(c * w, w);
            }
            void main() {
                vec3 src = uFilter.x > 0.0 ? sampleBox().rgb : texture2D(sTex, vTex).rgb;
                float y = dot(src, luma);
                float cr = (src.r - y) * 0.713;
                float cb = (src.b - y) * 0.564;
                float mask = smoothstep(0.012, 0.055, cr) * (1.0 - smoothstep(0.19, 0.28, cr));
                mask *= smoothstep(-0.24, -0.13, cb) * (1.0 - smoothstep(-0.015, 0.032, cb));
                mask *= smoothstep(0.055, 0.18, y) * (1.0 - smoothstep(0.82, 1.0, y));
                vec3 color = src;
                if (uBeauty.x > 0.0 && mask > 0.0) {
                    vec2 a = uOffset, b = vec2(uOffset.x, -uOffset.y);
                    vec4 taps = tap(src, vTex+a) + tap(src, vTex-a) + tap(src, vTex+b) + tap(src, vTex-b);
                    vec3 soft = (src + taps.rgb) / (1.0 + taps.a);
                    color = mix(src, soft, uBeauty.x * 0.95);
                }
                float mid = 4.0 * y * (1.0 - y);
                color += mid * uBeauty.y * (1.0 - color) * vec3(0.21, 0.23, 0.25);
                color += mid * uBeauty.z * vec3(0.071, -0.017, 0.006);
                gl_FragColor = vec4(mix(src, clamp(color, 0.0, 1.0), mask), 1.0);
            }
            """
            ).trimIndent()

        private fun compile(type: Int, src: String): Int {
            val s = GLES20.glCreateShader(type)
            GLES20.glShaderSource(s, src)
            GLES20.glCompileShader(s)
            val ok = IntArray(1)
            GLES20.glGetShaderiv(s, GLES20.GL_COMPILE_STATUS, ok, 0)
            check(ok[0] != 0) { "shader compile failed: " + GLES20.glGetShaderInfoLog(s) }
            return s
        }

        private fun buildProgram(vs: String, fs: String): Int {
            val p = GLES20.glCreateProgram()
            GLES20.glAttachShader(p, compile(GLES20.GL_VERTEX_SHADER, vs))
            GLES20.glAttachShader(p, compile(GLES20.GL_FRAGMENT_SHADER, fs))
            GLES20.glLinkProgram(p)
            val ok = IntArray(1)
            GLES20.glGetProgramiv(p, GLES20.GL_LINK_STATUS, ok, 0)
            check(ok[0] != 0) { "program link failed: " + GLES20.glGetProgramInfoLog(p) }
            return p
        }

        private fun floats(vararg v: Float): FloatBuffer =
            ByteBuffer.allocateDirect(v.size * 4).order(ByteOrder.nativeOrder()).asFloatBuffer().apply {
                put(v)
                position(0)
            }
    }
}
