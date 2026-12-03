// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp.builder

import android.content.Context
import org.json.JSONObject
import java.io.File
import java.io.InputStream
import java.util.zip.ZipInputStream

data class TurnipMeta(
    val name: String,
    val driverVersion: String,
    val author: String,
    val libraryName: String,
    val description: String = "",
)

data class VulkanDriverInfo(
    val id: String,
    val name: String,
    val version: String,
    val author: String,
    val libraryFile: File?,
    val isSystem: Boolean = false,
)

/**
 * Manages Mesa Turnip / AdrenoTools custom Vulkan `.zip` driver packages stored inside
 * app-private storage (`filesDir/drivers/<id>/`) so `libaegis_ps4_runtime.so` can `dlopen`
 * them cleanly on Android 12–15 (Snapdragon 8 Gen 2 / AYN Thor).
 */
class TurnipDriverManager(private val context: Context) {

    companion object {
        const val SYSTEM_DRIVER_ID = "system_vulkan"
        private const val PREFS_NAME = "aegis_native_drivers"
        private const val KEY_SELECTED_ID = "selected_driver_id"

        fun parseAdrenoToolsMetaJson(jsonText: String): TurnipMeta? {
            return runCatching {
                val obj = JSONObject(jsonText)
                val name = obj.optString("name", "").trim()
                val lib = obj.optString("libraryName", "").trim()
                if (name.isBlank() && lib.isBlank()) return null
                TurnipMeta(
                    name = name.ifBlank { lib.removeSuffix(".so") },
                    driverVersion = obj.optString("driverVersion", obj.optString("version", "custom")).trim(),
                    author = obj.optString("author", "Mesa Turnip").trim(),
                    libraryName = lib.ifBlank { "libvulkan_freedreno.so" },
                    description = obj.optString("description", "").trim(),
                )
            }.getOrNull()
        }
    }

    private val prefs by lazy {
        context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
    }

    val driversRoot: File
        get() = File(context.filesDir, "drivers").apply { mkdirs() }

    fun listInstalledDrivers(): List<VulkanDriverInfo> {
        val list = mutableListOf(
            VulkanDriverInfo(
                id = SYSTEM_DRIVER_ID,
                name = "System Vulkan (Stock Adreno)",
                version = "Android Built-in",
                author = "Qualcomm / System",
                libraryFile = null,
                isSystem = true,
            ),
        )
        val dirs = driversRoot.listFiles()?.filter { it.isDirectory }?.sortedBy { it.name.lowercase() }.orEmpty()
        for (dir in dirs) {
            val metaFile = File(dir, "meta.json")
            val meta = if (metaFile.isFile) parseAdrenoToolsMetaJson(metaFile.readText()) else null
            val soFile = meta?.libraryName?.let { File(dir, it) }?.takeIf { it.isFile }
                ?: dir.listFiles()?.firstOrNull { it.extension.equals("so", ignoreCase = true) }
            if (soFile != null) {
                list += VulkanDriverInfo(
                    id = dir.name,
                    name = meta?.name ?: dir.name,
                    version = meta?.driverVersion ?: "custom",
                    author = meta?.author ?: "Custom ICD",
                    libraryFile = soFile,
                    isSystem = false,
                )
            }
        }
        return list
    }

    fun getSelectedDriverId(): String =
        prefs.getString(KEY_SELECTED_ID, SYSTEM_DRIVER_ID) ?: SYSTEM_DRIVER_ID

    fun setSelectedDriverId(id: String) {
        prefs.edit().putString(KEY_SELECTED_ID, id).apply()
    }

    fun getActiveDriver(): VulkanDriverInfo {
        val selected = getSelectedDriverId()
        val installed = listInstalledDrivers()
        return installed.firstOrNull { it.id == selected } ?: installed.first()
    }

    fun getActiveDriverLibraryPath(): String? =
        getActiveDriver().takeUnless { it.isSystem }?.libraryFile?.absolutePath

    fun deleteDriver(id: String): Boolean {
        if (id == SYSTEM_DRIVER_ID) return false
        if (getSelectedDriverId() == id) {
            setSelectedDriverId(SYSTEM_DRIVER_ID)
        }
        return File(driversRoot, id).deleteRecursively()
    }

    fun importDriverZip(input: InputStream, fallbackName: String): VulkanDriverInfo? {
        val safeId = fallbackName
            .substringBeforeLast('.')
            .replace(Regex("[^A-Za-z0-9._-]"), "_")
            .ifBlank { "turnip_${System.currentTimeMillis()}" }
        val targetDir = File(driversRoot, safeId).apply {
            deleteRecursively()
            mkdirs()
        }

        var metaText: String? = null
        var extractedSo: File? = null

        runCatching {
            ZipInputStream(input).use { zis ->
                while (true) {
                    val entry = zis.nextEntry ?: break
                    if (!entry.isDirectory) {
                        val baseName = File(entry.name).name
                        when {
                            baseName.equals("meta.json", ignoreCase = true) -> {
                                val bytes = zis.readBytes()
                                metaText = bytes.decodeToString()
                                File(targetDir, "meta.json").writeBytes(bytes)
                            }
                            baseName.endsWith(".so", ignoreCase = true) -> {
                                val outSo = File(targetDir, baseName)
                                outSo.outputStream().use { os -> zis.copyTo(os) }
                                outSo.setReadable(true, false)
                                outSo.setExecutable(true, false)
                                if (extractedSo == null || baseName.contains("freedreno", ignoreCase = true) ||
                                    baseName.contains("vulkan", ignoreCase = true)
                                ) {
                                    extractedSo = outSo
                                }
                            }
                        }
                    }
                    zis.closeEntry()
                }
            }
        }.onFailure {
            targetDir.deleteRecursively()
            return null
        }

        val soFile = extractedSo
        if (soFile == null || !soFile.isFile) {
            targetDir.deleteRecursively()
            return null
        }

        val meta = metaText?.let { parseAdrenoToolsMetaJson(it) }
        setSelectedDriverId(safeId)
        return VulkanDriverInfo(
            id = safeId,
            name = meta?.name ?: safeId,
            version = meta?.driverVersion ?: "custom",
            author = meta?.author ?: "Mesa Turnip",
            libraryFile = soFile,
            isSystem = false,
        )
    }
}
