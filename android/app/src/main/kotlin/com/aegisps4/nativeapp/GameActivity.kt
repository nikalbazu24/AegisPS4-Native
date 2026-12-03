// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp

import android.app.Activity
import android.graphics.Color
import android.graphics.Typeface
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.ScrollView
import android.widget.TextView
import com.aegisps4.nativeapp.builder.HardwareProfiler
import com.aegisps4.nativeapp.dualscreen.CompanionTelemetry
import com.aegisps4.nativeapp.dualscreen.SecondaryDisplayManager
import com.aegisps4.nativeapp.dualscreen.ThorCompanionPresentation
import com.aegisps4.nativeapp.runtime.AegisNativeBridge
import com.aegisps4.nativeapp.runtime.RuntimeLogListener
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Fullscreen Vulkan host Activity that loads and runs a locally built `libps4_game.so`
 * on the primary screen while driving the AYN Thor DualShock 4 Touchpad + live telemetry
 * on the secondary screen.
 */
class GameActivity : Activity(), SurfaceHolder.Callback {

    companion object {
        const val EXTRA_TITLE = "extra_title"
        const val EXTRA_BUILD_DIR = "extra_build_dir"
        const val EXTRA_APP_DIR = "extra_app_dir"
        const val EXTRA_DRIVER_PATH = "extra_driver_path"

        private const val DS4_L3 = 0x00000002
        private const val DS4_R3 = 0x00000004
        private const val DS4_OPTIONS = 0x00000008
        private const val DS4_UP = 0x00000010
        private const val DS4_RIGHT = 0x00000020
        private const val DS4_DOWN = 0x00000040
        private const val DS4_LEFT = 0x00000080
        private const val DS4_L2 = 0x00000100
        private const val DS4_R2 = 0x00000200
        private const val DS4_L1 = 0x00000400
        private const val DS4_R1 = 0x00000800
        private const val DS4_TRIANGLE = 0x00001000
        private const val DS4_CIRCLE = 0x00002000
        private const val DS4_CROSS = 0x00004000
        private const val DS4_SQUARE = 0x00008000
    }

    private lateinit var surfaceView: SurfaceView
    private lateinit var hudView: TextView
    private lateinit var logView: TextView
    private lateinit var logScroll: ScrollView

    private var secondaryDisplayManager: SecondaryDisplayManager? = null
    private var companionPresentation: ThorCompanionPresentation? = null

    private val mainHandler = Handler(Looper.getMainLooper())
    private val guestStarted = AtomicBoolean(false)
    private val logLines = ArrayDeque<String>(64)

    private var gameTitle: String = "PS4 Native Game"
    private var buildDir: String = ""
    private var appDir: String = ""
    private var driverPath: String? = null
    private var presetLabel: String = "ARM64 Native"

    private var buttonsMask: Int = 0
    private var lx = 128
    private var ly = 128
    private var rx = 128
    private var ry = 128
    private var l2 = 0
    private var r2 = 0

    private val telemetryTicker = object : Runnable {
        override fun run() {
            val loaded = AegisNativeBridge.ensureLoaded()
            val fps = if (loaded) AegisNativeBridge.nativeGetFps() else 0
            val frames = if (loaded) AegisNativeBridge.nativeGetFrameCount() else 0L
            val gpu = if (loaded) AegisNativeBridge.nativeGetGpuDriverName() else "Vulkan"
            val shaders = if (loaded) AegisNativeBridge.nativeGetShadersCompiled() else 0
            val pipelines = if (loaded) AegisNativeBridge.nativeGetPipelinesCached() else 0
            val draws = if (loaded) AegisNativeBridge.nativeGetDrawCalls() else 0L
            val mem = HardwareProfiler.readLiveMemory(this@GameActivity)

            hudView.text = "$gameTitle · $fps FPS · Frames $frames · SPIR-V $shaders · PSO $pipelines · Draws $draws · RAM ${mem.usedMb}/${mem.totalMb} MB · $gpu"
            companionPresentation?.updateTelemetry(
                CompanionTelemetry(
                    fps = fps,
                    usedRamMb = mem.usedMb,
                    totalRamMb = mem.totalMb,
                    lowMemory = mem.lowMemory,
                    presetLabel = presetLabel,
                    sessionState = "RUNNING AOT · SPIR-V $shaders",
                    statusDetail = "$gpu · PSO $pipelines · Draws $draws",
                ),
            )
            mainHandler.postDelayed(this, 500L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)

        gameTitle = intent.getStringExtra(EXTRA_TITLE) ?: "PS4 Native Game"
        buildDir = intent.getStringExtra(EXTRA_BUILD_DIR).orEmpty()
        appDir = intent.getStringExtra(EXTRA_APP_DIR) ?: buildDir
        driverPath = intent.getStringExtra(EXTRA_DRIVER_PATH)
        presetLabel = HardwareProfiler.inspect(this).tier.label

        val root = FrameLayout(this).apply {
            setBackgroundColor(Color.parseColor("#070B14"))
        }

        surfaceView = SurfaceView(this).apply {
            holder.addCallback(this@GameActivity)
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT,
            )
        }
        root.addView(surfaceView)

        hudView = TextView(this).apply {
            text = "$gameTitle · Inicializando Vulkan + ARM64 AOT..."
            setTextColor(Color.parseColor("#E2E8F0"))
            setBackgroundColor(Color.parseColor("#AA070B14"))
            textSize = 12f
            typeface = Typeface.MONOSPACE
            setPadding(24, 14, 24, 14)
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.TOP,
            )
        }
        root.addView(hudView)

        logView = TextView(this).apply {
            setTextColor(Color.parseColor("#93C5FD"))
            textSize = 11f
            typeface = Typeface.MONOSPACE
            setPadding(24, 12, 24, 24)
        }
        logScroll = ScrollView(this).apply {
            setBackgroundColor(Color.parseColor("#88070B14"))
            addView(logView)
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                320,
                Gravity.BOTTOM,
            )
        }
        root.addView(logScroll)
        setContentView(root)

        if (!AegisNativeBridge.ensureLoaded()) {
            appendLog("ERROR: No se pudo cargar libaegis_ps4_runtime.so")
            return
        }
        if (!driverPath.isNullOrBlank()) {
            AegisNativeBridge.nativeSetCustomDriver(driverPath)
        }

        secondaryDisplayManager = SecondaryDisplayManager(this).apply {
            startObserving { display ->
                companionPresentation?.dismiss()
                companionPresentation = null
                if (display != null) {
                    companionPresentation = ThorCompanionPresentation(
                        outerContext = this@GameActivity,
                        display = display,
                        onTouchpadChanged = { down, tx, ty, mask ->
                            AegisNativeBridge.nativeUpdateTouchpad(down, tx, ty, mask)
                        },
                        onQuickMenuPressed = {
                            logScroll.visibility =
                                if (logScroll.visibility == View.VISIBLE) View.GONE else View.VISIBLE
                        },
                    ).apply { show() }
                }
            }
        }
    }

    override fun surfaceCreated(holder: SurfaceHolder) {
        if (!AegisNativeBridge.ensureLoaded()) return
        AegisNativeBridge.nativeSetSurface(holder.surface)
        if (guestStarted.compareAndSet(false, true)) {
            startGuestThread()
        }
        mainHandler.removeCallbacks(telemetryTicker)
        mainHandler.post(telemetryTicker)
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
        if (AegisNativeBridge.ensureLoaded()) {
            AegisNativeBridge.nativeSetSurface(holder.surface)
        }
    }

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        mainHandler.removeCallbacks(telemetryTicker)
        if (AegisNativeBridge.ensureLoaded()) {
            AegisNativeBridge.nativeSetSurface(null)
        }
    }

    private fun startGuestThread() {
        Thread({
            appendLog("Cargando libps4_game.so desde $buildDir ...")
            val rc = AegisNativeBridge.nativeLaunchGame(
                buildDir = buildDir,
                appDir = appDir,
                progName = "/app0/eboot.bin",
                logListener = object : RuntimeLogListener {
                    override fun onRuntimeLog(line: String) {
                        appendLog(line)
                    }
                },
            )
            appendLog("Sesión nativa finalizada (code=$rc)")
        }, "aegis-guest-host").start()
    }

    private fun appendLog(line: String) {
        mainHandler.post {
            if (logLines.size >= 50) logLines.removeFirst()
            logLines.addLast(line)
            logView.text = logLines.joinToString("\n")
            logScroll.post { logScroll.fullScroll(View.FOCUS_DOWN) }
        }
    }

    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val bit = mapKeyCodeToDs4(event.keyCode)
        if (bit != 0) {
            buttonsMask = when (event.action) {
                KeyEvent.ACTION_DOWN -> buttonsMask or bit
                KeyEvent.ACTION_UP -> buttonsMask and bit.inv()
                else -> buttonsMask
            }
            pushPadState()
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    override fun dispatchGenericMotionEvent(event: MotionEvent): Boolean {
        if (event.action == MotionEvent.ACTION_MOVE) {
            lx = axisToByte(event.getAxisValue(MotionEvent.AXIS_X))
            ly = axisToByte(event.getAxisValue(MotionEvent.AXIS_Y))
            rx = axisToByte(event.getAxisValue(MotionEvent.AXIS_Z))
            ry = axisToByte(event.getAxisValue(MotionEvent.AXIS_RZ))
            l2 = (event.getAxisValue(MotionEvent.AXIS_LTRIGGER).coerceIn(0f, 1f) * 255f).toInt()
            r2 = (event.getAxisValue(MotionEvent.AXIS_RTRIGGER).coerceIn(0f, 1f) * 255f).toInt()
            pushPadState()
            return true
        }
        return super.dispatchGenericMotionEvent(event)
    }

    private fun pushPadState() {
        if (AegisNativeBridge.ensureLoaded()) {
            AegisNativeBridge.nativeUpdatePad(buttonsMask, lx, ly, rx, ry, l2, r2)
        }
    }

    private fun axisToByte(v: Float): Int = ((v.coerceIn(-1f, 1f) + 1f) * 127.5f).toInt().coerceIn(0, 255)

    private fun mapKeyCodeToDs4(keyCode: Int): Int = when (keyCode) {
        KeyEvent.KEYCODE_BUTTON_A -> DS4_CROSS
        KeyEvent.KEYCODE_BUTTON_B -> DS4_CIRCLE
        KeyEvent.KEYCODE_BUTTON_X -> DS4_SQUARE
        KeyEvent.KEYCODE_BUTTON_Y -> DS4_TRIANGLE
        KeyEvent.KEYCODE_BUTTON_L1 -> DS4_L1
        KeyEvent.KEYCODE_BUTTON_R1 -> DS4_R1
        KeyEvent.KEYCODE_BUTTON_L2 -> DS4_L2
        KeyEvent.KEYCODE_BUTTON_R2 -> DS4_R2
        KeyEvent.KEYCODE_BUTTON_THUMBL -> DS4_L3
        KeyEvent.KEYCODE_BUTTON_THUMBR -> DS4_R3
        KeyEvent.KEYCODE_BUTTON_START -> DS4_OPTIONS
        KeyEvent.KEYCODE_DPAD_UP -> DS4_UP
        KeyEvent.KEYCODE_DPAD_DOWN -> DS4_DOWN
        KeyEvent.KEYCODE_DPAD_LEFT -> DS4_LEFT
        KeyEvent.KEYCODE_DPAD_RIGHT -> DS4_RIGHT
        else -> 0
    }

    override fun onDestroy() {
        mainHandler.removeCallbacks(telemetryTicker)
        companionPresentation?.dismiss()
        secondaryDisplayManager?.stopObserving()
        if (AegisNativeBridge.ensureLoaded()) {
            AegisNativeBridge.nativeRequestStop()
            AegisNativeBridge.nativeSetSurface(null)
        }
        super.onDestroy()
    }
}
