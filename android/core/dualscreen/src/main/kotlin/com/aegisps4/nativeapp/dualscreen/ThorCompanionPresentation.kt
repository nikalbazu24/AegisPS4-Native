// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp.dualscreen

import android.app.Presentation
import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RectF
import android.graphics.Typeface
import android.os.Bundle
import android.view.Display
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView

object Ds4Mask {
    const val OPTIONS = 0x00000008
    const val TOUCHPAD_CLICK = 0x00100000
}

data class CompanionTelemetry(
    val fps: Int = 0,
    val usedRamMb: Long = 0L,
    val totalRamMb: Long = 0L,
    val lowMemory: Boolean = false,
    val presetLabel: String = "Thor Pro 12 GB",
    val sessionState: String = "NATIVE STANDBY",
    val statusDetail: String = "ARM64 AOT · Vulkan",
) {
    val ramUsagePercent: Int
        get() = if (totalRamMb <= 0L) 0 else ((usedRamMb * 100L) / totalRamMb).toInt().coerceIn(0, 100)
}

/**
 * Low-latency DualShock 4 Touchpad mapped to native PS4 touchpad dimensions (1920x943).
 */
class Ds4TouchpadView(
    context: Context,
    private val onTouchUpdate: (down: Boolean, tx: Int, ty: Int) -> Unit,
) : View(context) {

    private var touchDown = false
    private var lastNormX = 0.5f
    private var lastNormY = 0.5f
    private var lastTx = 960
    private var lastTy = 471

    private val bgPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#0F172A")
        style = Paint.Style.FILL
    }
    private val borderPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#38BDF8")
        style = Paint.Style.STROKE
        strokeWidth = 4f
    }
    private val gridPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#1E293B")
        style = Paint.Style.STROKE
        strokeWidth = 2f
    }
    private val dotPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#38BDF8")
        style = Paint.Style.FILL
    }
    private val haloPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#4438BDF8")
        style = Paint.Style.FILL
    }
    private val labelPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.parseColor("#94A3B8")
        textSize = 32f
        typeface = Typeface.MONOSPACE
        textAlign = Paint.Align.CENTER
    }
    private val bounds = RectF()

    override fun onDraw(canvas: Canvas) {
        super.onDraw(canvas)
        val pad = 12f
        bounds.set(pad, pad, width - pad, height - pad)
        canvas.drawRoundRect(bounds, 28f, 28f, bgPaint)
        canvas.drawRoundRect(bounds, 28f, 28f, borderPaint)

        for (i in 1 until 6) {
            val x = pad + (bounds.width() * i / 6f)
            canvas.drawLine(x, pad + 16f, x, height - pad - 16f, gridPaint)
        }
        for (j in 1 until 4) {
            val y = pad + (bounds.height() * j / 4f)
            canvas.drawLine(pad + 16f, y, width - pad - 16f, y, gridPaint)
        }

        val label = if (touchDown) {
            "DS4 TOUCHPAD · ($lastTx, $lastTy)"
        } else {
            "AEGIS NATIVE DS4 TOUCHPAD · 1920x943"
        }
        canvas.drawText(label, width / 2f, height / 2f + 12f, labelPaint)

        if (touchDown) {
            val cx = pad + lastNormX * bounds.width()
            val cy = pad + lastNormY * bounds.height()
            canvas.drawCircle(cx, cy, 46f, haloPaint)
            canvas.drawCircle(cx, cy, 16f, dotPaint)
        }
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        val w = width.coerceAtLeast(1).toFloat()
        val h = height.coerceAtLeast(1).toFloat()
        val normX = (event.x / w).coerceIn(0f, 1f)
        val normY = (event.y / h).coerceIn(0f, 1f)
        val tx = (normX * 1919f).toInt().coerceIn(0, 1919)
        val ty = (normY * 942f).toInt().coerceIn(0, 942)

        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN, MotionEvent.ACTION_MOVE -> {
                touchDown = true
                lastNormX = normX
                lastNormY = normY
                lastTx = tx
                lastTy = ty
                onTouchUpdate(true, tx, ty)
                invalidate()
                return true
            }

            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                touchDown = false
                onTouchUpdate(false, tx, ty)
                invalidate()
                return true
            }
        }
        return super.onTouchEvent(event)
    }
}

/**
 * Secondary AMOLED Presentation rendered on the AYN Thor bottom display.
 */
class ThorCompanionPresentation(
    outerContext: Context,
    display: Display,
    private val onTouchpadChanged: (down: Boolean, tx: Int, ty: Int, buttonMask: Int) -> Unit,
    private val onQuickMenuPressed: () -> Unit,
) : Presentation(outerContext, display) {

    private var telemetryHeader: TextView? = null
    private var memoryBadge: TextView? = null
    private var detailSubheader: TextView? = null
    private var currentButtonMask: Int = 0
    private var lastTouchDown: Boolean = false
    private var lastTx: Int = 960
    private var lastTy: Int = 471

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        val root = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.parseColor("#070B14"))
            setPadding(20, 14, 20, 14)
        }

        val headerRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(8, 4, 8, 4)
        }

        val titleView = TextView(context).apply {
            text = "AEGIS PS4 NATIVE · STANDBY · 0 FPS"
            setTextColor(Color.parseColor("#E2E8F0"))
            textSize = 13f
            typeface = Typeface.MONOSPACE
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f)
        }
        telemetryHeader = titleView

        val ramView = TextView(context).apply {
            text = "RAM --%"
            setTextColor(Color.parseColor("#38BDF8"))
            textSize = 13f
            typeface = Typeface.MONOSPACE
        }
        memoryBadge = ramView

        headerRow.addView(titleView)
        headerRow.addView(ramView)
        root.addView(headerRow)

        val subView = TextView(context).apply {
            text = "ARM64 AOT · Vulkan · Dual-Screen Ready"
            setTextColor(Color.parseColor("#64748B"))
            textSize = 11f
            typeface = Typeface.MONOSPACE
            setPadding(8, 0, 8, 10)
        }
        detailSubheader = subView
        root.addView(subView)

        val touchpad = Ds4TouchpadView(context) { down, tx, ty ->
            lastTouchDown = down
            lastTx = tx
            lastTy = ty
            onTouchpadChanged(down, tx, ty, currentButtonMask)
        }.apply {
            layoutParams = LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT,
                0,
                1f,
            )
        }
        root.addView(touchpad)

        val buttonRow = LinearLayout(context).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            setPadding(0, 10, 0, 0)
        }

        buttonRow.addView(createHoldButton("TOUCH CLICK", Ds4Mask.TOUCHPAD_CLICK))
        buttonRow.addView(createHoldButton("OPTIONS", Ds4Mask.OPTIONS))
        buttonRow.addView(
            Button(context).apply {
                text = "AEGIS MENU"
                setTextColor(Color.WHITE)
                setBackgroundColor(Color.parseColor("#1D4ED8"))
                layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
                    marginStart = 8
                }
                setOnClickListener { onQuickMenuPressed() }
            },
        )

        root.addView(buttonRow)
        setContentView(root)
    }

    fun updateTelemetry(telemetry: CompanionTelemetry) {
        telemetryHeader?.text =
            "AEGIS NATIVE · ${telemetry.sessionState} · ${telemetry.fps} FPS · ${telemetry.presetLabel}"
        detailSubheader?.text = telemetry.statusDetail
        if (telemetry.totalRamMb > 0L) {
            val pct = telemetry.ramUsagePercent
            memoryBadge?.text = "RAM ${telemetry.usedRamMb}/${telemetry.totalRamMb} MB ($pct%)"
            memoryBadge?.setTextColor(
                when {
                    pct >= 85 || telemetry.lowMemory -> Color.parseColor("#F87171")
                    pct >= 75 -> Color.parseColor("#FBBF24")
                    else -> Color.parseColor("#34D399")
                },
            )
        }
    }

    private fun createHoldButton(label: String, flag: Int): Button =
        Button(context).apply {
            text = label
            setTextColor(Color.parseColor("#E2E8F0"))
            setBackgroundColor(Color.parseColor("#1E293B"))
            layoutParams = LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f).apply {
                marginEnd = 8
            }
            setOnTouchListener { view, event ->
                when (event.actionMasked) {
                    MotionEvent.ACTION_DOWN -> {
                        currentButtonMask = currentButtonMask or flag
                        onTouchpadChanged(lastTouchDown, lastTx, lastTy, currentButtonMask)
                        view.isPressed = true
                        true
                    }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                        currentButtonMask = currentButtonMask and flag.inv()
                        onTouchpadChanged(lastTouchDown, lastTx, lastTy, currentButtonMask)
                        view.isPressed = false
                        true
                    }
                    else -> false
                }
            }
        }
}
