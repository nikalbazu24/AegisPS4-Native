// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp.runtime

import android.view.Surface

interface RuntimeLogListener {
    fun onRuntimeLog(line: String)
}

/**
 * JNI bridge to precompiled `libaegis_ps4_runtime.so` (Orbis HLE + Vulkan/Turnip + AAudio + DS4 Pad).
 */
object AegisNativeBridge {

    private var loaded: Boolean = false

    fun ensureLoaded(): Boolean {
        if (loaded) return true
        return runCatching {
            System.loadLibrary("aegis_ps4_runtime")
            loaded = true
            true
        }.getOrDefault(false)
    }

    @JvmStatic external fun nativeSetSurface(surface: Surface?)
    @JvmStatic external fun nativeSetCustomDriver(driverPath: String?)
    @JvmStatic external fun nativeLaunchGame(
        buildDir: String,
        appDir: String?,
        progName: String?,
        logListener: RuntimeLogListener?,
    ): Int
    @JvmStatic external fun nativeRequestStop()
    @JvmStatic external fun nativeUpdatePad(
        buttons: Int,
        lx: Int,
        ly: Int,
        rx: Int,
        ry: Int,
        l2: Int,
        r2: Int,
    )
    @JvmStatic external fun nativeUpdateTouchpad(
        down: Boolean,
        tx: Int,
        ty: Int,
        extraButtons: Int,
    )
    @JvmStatic external fun nativeGetFps(): Int
    @JvmStatic external fun nativeGetFrameCount(): Long
    @JvmStatic external fun nativeGetGpuDriverName(): String
    @JvmStatic external fun nativeGetShadersCompiled(): Int
    @JvmStatic external fun nativeGetPipelinesCached(): Int
    @JvmStatic external fun nativeGetDrawCalls(): Long
    @JvmStatic external fun nativeGetComputeDispatches(): Long
}
