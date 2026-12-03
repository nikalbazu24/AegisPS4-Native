// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp.builder

import android.content.Context
import org.w3c.dom.Element
import org.xml.sax.InputSource
import java.io.File
import java.io.InputStream
import java.io.StringReader
import javax.xml.parsers.DocumentBuilderFactory

data class GamePatchOption(
    val name: String,
    val appVer: String,
    val appElf: String,
    val author: String,
    val lineCount: Int,
)

data class GamePatchFile(
    val file: File,
    val titleIds: Set<String>,
    val patches: List<GamePatchOption>,
)

/**
 * Parses and manages shadPS4-format `.xml` game patch files (`--patches <xml> --patch <name>`)
 * so users can enable 60 FPS / resolution / stability patches right inside the On-Device Builder.
 */
class PatchKitManager(private val context: Context) {

    companion object {
        private const val PREFS_NAME = "aegis_native_patches"

        fun parseShadPs4PatchXml(xmlText: String, sourceFile: File): GamePatchFile? {
            return runCatching {
                val factory = DocumentBuilderFactory.newInstance().apply {
                    isNamespaceAware = false
                }
                val doc = factory.newDocumentBuilder().parse(InputSource(StringReader(xmlText)))
                doc.documentElement.normalize()

                val titleIds = linkedSetOf<String>()
                val idNodes = doc.getElementsByTagName("ID")
                for (i in 0 until idNodes.length) {
                    val v = idNodes.item(i)?.textContent?.trim().orEmpty()
                    if (v.isNotEmpty()) titleIds += v.uppercase()
                }

                val patches = mutableListOf<GamePatchOption>()
                val metaNodes = doc.getElementsByTagName("Metadata")
                for (i in 0 until metaNodes.length) {
                    val el = metaNodes.item(i) as? Element ?: continue
                    val name = el.getAttribute("Name").trim()
                    if (name.isEmpty()) continue
                    val appVer = el.getAttribute("AppVer").trim().ifEmpty { "*" }
                    val appElf = el.getAttribute("AppElf").trim().ifEmpty { "eboot.bin" }
                    val author = el.getAttribute("Author").trim()
                    val lines = el.getElementsByTagName("Line").length
                    patches += GamePatchOption(
                        name = name,
                        appVer = appVer,
                        appElf = appElf,
                        author = author,
                        lineCount = lines,
                    )
                }

                if (patches.isEmpty()) return null
                GamePatchFile(file = sourceFile, titleIds = titleIds, patches = patches)
            }.getOrNull()
        }
    }

    private val prefs by lazy {
        context.getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)
    }

    val patchesRoot: File
        get() = File(context.filesDir, "patches").apply { mkdirs() }

    fun importPatchXml(input: InputStream, filename: String): GamePatchFile? {
        val safeName = filename
            .replace(Regex("[^A-Za-z0-9._-]"), "_")
            .let { if (it.endsWith(".xml", ignoreCase = true)) it else "$it.xml" }
        val dst = File(patchesRoot, safeName)
        val xmlText = input.bufferedReader().use { it.readText() }
        val parsed = parseShadPs4PatchXml(xmlText, dst) ?: return null
        dst.writeText(xmlText)
        return parsed
    }

    fun listAllPatchFiles(): List<GamePatchFile> {
        val files = patchesRoot.listFiles()
            ?.filter { it.isFile && it.extension.equals("xml", ignoreCase = true) }
            ?.sortedBy { it.name.lowercase() }
            .orEmpty()
        return files.mapNotNull { file ->
            runCatching { parseShadPs4PatchXml(file.readText(), file) }.getOrNull()
        }
    }

    fun findPatchFileForGame(titleId: String): GamePatchFile? {
        val norm = titleId.trim().uppercase()
        return listAllPatchFiles().firstOrNull { pf ->
            pf.titleIds.isEmpty() || norm in pf.titleIds
        }
    }

    fun getEnabledPatches(titleId: String): Set<String> {
        val key = "enabled_${titleId.trim().uppercase()}"
        return prefs.getStringSet(key, emptySet())?.toSet().orEmpty()
    }

    fun togglePatch(titleId: String, patchName: String, enabled: Boolean): Set<String> {
        val key = "enabled_${titleId.trim().uppercase()}"
        val updated = getEnabledPatches(titleId).toMutableSet()
        if (enabled) updated += patchName else updated -= patchName
        prefs.edit().putStringSet(key, updated).apply()
        return updated
    }
}
