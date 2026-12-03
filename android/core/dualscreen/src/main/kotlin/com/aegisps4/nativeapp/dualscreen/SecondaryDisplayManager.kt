// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp.dualscreen

import android.content.Context
import android.hardware.display.DisplayManager
import android.os.Handler
import android.os.Looper
import android.view.Display

data class SecondaryDisplayInfo(
    val displayId: Int,
    val name: String,
    val widthPx: Int,
    val heightPx: Int,
    val refreshRateHz: Float,
)

/**
 * Detects and tracks secondary displays on dual-screen handhelds like the AYN Thor
 * (6" primary AMOLED + 3.92" secondary AMOLED).
 */
class SecondaryDisplayManager(context: Context) {

    private val displayManager =
        context.getSystemService(Context.DISPLAY_SERVICE) as DisplayManager
    private val mainHandler = Handler(Looper.getMainLooper())
    private var listener: DisplayManager.DisplayListener? = null

    fun findSecondaryDisplay(): Display? {
        val presentationDisplays =
            displayManager.getDisplays(DisplayManager.DISPLAY_CATEGORY_PRESENTATION)
        if (presentationDisplays.isNotEmpty()) {
            return presentationDisplays.first()
        }
        return displayManager.displays.firstOrNull { it.displayId != Display.DEFAULT_DISPLAY }
    }

    fun inspectSecondaryDisplay(): SecondaryDisplayInfo? {
        val display = findSecondaryDisplay() ?: return null
        val mode = display.mode
        return SecondaryDisplayInfo(
            displayId = display.displayId,
            name = display.name ?: "Secondary Display",
            widthPx = mode.physicalWidth,
            heightPx = mode.physicalHeight,
            refreshRateHz = mode.refreshRate,
        )
    }

    fun startObserving(onDisplayChanged: (Display?) -> Unit) {
        stopObserving()
        val displayListener = object : DisplayManager.DisplayListener {
            override fun onDisplayAdded(displayId: Int) = onDisplayChanged(findSecondaryDisplay())
            override fun onDisplayRemoved(displayId: Int) = onDisplayChanged(findSecondaryDisplay())
            override fun onDisplayChanged(displayId: Int) = onDisplayChanged(findSecondaryDisplay())
        }
        listener = displayListener
        displayManager.registerDisplayListener(displayListener, mainHandler)
        onDisplayChanged(findSecondaryDisplay())
    }

    fun stopObserving() {
        listener?.let { displayManager.unregisterDisplayListener(it) }
        listener = null
    }
}
