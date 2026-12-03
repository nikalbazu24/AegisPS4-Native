// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp.builder

import android.app.ActivityManager
import android.content.Context
import android.hardware.display.DisplayManager
import android.os.Build
import kotlin.math.roundToInt

enum class VulkanDriverKind(val displayName: String) {
    MESA_TURNIP("Mesa Turnip (Adreno)"),
    SYSTEM_VULKAN("System Vulkan"),
    PANVK_EXPERIMENTAL("PanVK (Mali)"),
}

enum class DeviceTier(
    val label: String,
    val buildWorkers: Int,
    val maxMemoryBudgetMb: Int,
) {
    SAFE_8GB("8 GB Safe (Indies/2D)", buildWorkers = 2, maxMemoryBudgetMb = 3072),
    THOR_PRO_12GB("Thor Pro 12 GB Balanced", buildWorkers = 4, maxMemoryBudgetMb = 6144),
    FLAGSHIP_16GB("Flagship 16 GB+ Max", buildWorkers = 6, maxMemoryBudgetMb = 8192),
}

data class DeviceHardwareProfile(
    val manufacturer: String,
    val model: String,
    val socModel: String,
    val totalRamGb: Int,
    val cpuCores: Int,
    val displayCount: Int,
    val tier: DeviceTier,
    val driverKind: VulkanDriverKind,
    val isAynThor: Boolean,
)

data class LiveMemorySnapshot(
    val totalMb: Long,
    val usedMb: Long,
    val availableMb: Long,
    val lowMemory: Boolean,
)

object HardwareProfiler {

    fun classify(
        manufacturer: String,
        model: String,
        socModel: String,
        totalRamBytes: Long,
        cpuCores: Int,
        displayCount: Int,
    ): DeviceHardwareProfile {
        val ramGb = (totalRamBytes.toDouble() / (1024.0 * 1024.0 * 1024.0)).roundToInt().coerceAtLeast(1)
        val socUp = socModel.uppercase()
        val modelUp = model.uppercase()
        val mfgUp = manufacturer.uppercase()

        val isQualcomm = socUp.contains("SM8") || socUp.contains("SNAPDRAGON") ||
            socUp.contains("KALA") || socUp.contains("PINEAPPLE") || socUp.contains("SUN")
        val isMali = socUp.contains("MT6") || socUp.contains("DIMENSITY") ||
            socUp.contains("EXYNOS") || socUp.contains("TENSOR")

        val driver = when {
            isQualcomm -> VulkanDriverKind.MESA_TURNIP
            isMali -> VulkanDriverKind.PANVK_EXPERIMENTAL
            else -> VulkanDriverKind.SYSTEM_VULKAN
        }

        val tier = when {
            ramGb <= 9 -> DeviceTier.SAFE_8GB
            ramGb <= 13 -> DeviceTier.THOR_PRO_12GB
            else -> DeviceTier.FLAGSHIP_16GB
        }

        val isThor = (mfgUp.contains("AYN") || modelUp.contains("THOR")) &&
            (displayCount >= 2 || modelUp.contains("THOR"))

        return DeviceHardwareProfile(
            manufacturer = manufacturer,
            model = model,
            socModel = socModel.ifBlank { "ARM64 SoC" },
            totalRamGb = ramGb,
            cpuCores = cpuCores.coerceAtLeast(1),
            displayCount = displayCount.coerceAtLeast(1),
            tier = tier,
            driverKind = driver,
            isAynThor = isThor,
        )
    }

    fun inspect(context: Context): DeviceHardwareProfile {
        val am = context.getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
        val mi = ActivityManager.MemoryInfo()
        am.getMemoryInfo(mi)

        val dm = context.getSystemService(Context.DISPLAY_SERVICE) as DisplayManager
        val soc = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) Build.SOC_MODEL else Build.HARDWARE

        return classify(
            manufacturer = Build.MANUFACTURER,
            model = Build.MODEL,
            socModel = soc,
            totalRamBytes = mi.totalMem,
            cpuCores = Runtime.getRuntime().availableProcessors(),
            displayCount = dm.displays.size,
        )
    }

    fun readLiveMemory(context: Context): LiveMemorySnapshot {
        val am = context.getSystemService(Context.ACTIVITY_SERVICE) as ActivityManager
        val mi = ActivityManager.MemoryInfo()
        am.getMemoryInfo(mi)
        val totalMb = mi.totalMem / (1024L * 1024L)
        val availMb = mi.availMem / (1024L * 1024L)
        return LiveMemorySnapshot(
            totalMb = totalMb,
            usedMb = (totalMb - availMb).coerceAtLeast(0L),
            availableMb = availMb,
            lowMemory = mi.lowMemory,
        )
    }
}
