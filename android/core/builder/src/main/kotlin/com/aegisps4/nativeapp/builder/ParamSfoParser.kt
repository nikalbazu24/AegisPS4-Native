// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp.builder

import java.io.File
import java.nio.ByteBuffer
import java.nio.ByteOrder

data class Ps4SfoMetadata(
    val title: String,
    val titleId: String,
    val appVersion: String,
    val category: String,
)

/**
 * Pure-Kotlin reader for PlayStation 4 `sce_sys/param.sfo` binary metadata files.
 */
object ParamSfoParser {
    private const val SFO_MAGIC = 0x46535000 // "\0PSF" little-endian
    private const val FMT_UTF8 = 0x0204
    private const val FMT_UTF8_SPECIAL = 0x0004

    fun parseFile(file: File): Ps4SfoMetadata? {
        if (!file.isFile || file.length() < 20L || file.length() > 1024L * 1024L) return null
        return runCatching { parseBytes(file.readBytes()) }.getOrNull()
    }

    fun parseBytes(bytes: ByteArray): Ps4SfoMetadata? {
        if (bytes.size < 20) return null
        val buf = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        val magic = buf.int
        if (magic != SFO_MAGIC) return null

        buf.int // version
        val keyTableOffset = buf.int
        val dataTableOffset = buf.int
        val entryCount = buf.int
        if (entryCount <= 0 || entryCount > 512) return null

        val fields = mutableMapOf<String, String>()
        for (i in 0 until entryCount) {
            val entryOff = 20 + i * 16
            if (entryOff + 16 > bytes.size) break
            val keyOff = buf.getShort(entryOff).toInt() and 0xFFFF
            val fmt = buf.getShort(entryOff + 2).toInt() and 0xFFFF
            val dataLen = buf.getInt(entryOff + 4)
            val dataOff = buf.getInt(entryOff + 12)

            val keyStart = keyTableOffset + keyOff
            if (keyStart < 0 || keyStart >= bytes.size) continue
            var keyEnd = keyStart
            while (keyEnd < bytes.size && bytes[keyEnd] != 0.toByte()) keyEnd++
            val key = String(bytes, keyStart, keyEnd - keyStart, Charsets.UTF_8)

            if (fmt == FMT_UTF8 || fmt == FMT_UTF8_SPECIAL) {
                val valStart = dataTableOffset + dataOff
                if (valStart >= 0 && dataLen > 0 && valStart + dataLen <= bytes.size) {
                    var valEnd = valStart + dataLen
                    while (valEnd > valStart && bytes[valEnd - 1] == 0.toByte()) valEnd--
                    fields[key] = String(bytes, valStart, valEnd - valStart, Charsets.UTF_8).trim()
                }
            }
        }

        val titleId = fields["TITLE_ID"].orEmpty().ifBlank { "UNKNOWN" }
        val title = fields["TITLE"].orEmpty().ifBlank { titleId }
        val appVer = fields["APP_VER"].orEmpty().ifBlank { "01.00" }
        val cat = fields["CATEGORY"].orEmpty().ifBlank { "gd" }
        return Ps4SfoMetadata(
            title = title,
            titleId = titleId,
            appVersion = appVer,
            category = cat,
        )
    }
}
