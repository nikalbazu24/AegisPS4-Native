// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp.builder

import org.json.JSONObject

sealed class RecompEvent {
    data class Progress(
        val stage: String,
        val current: Long,
        val total: Long,
        val unit: String,
        val detail: String,
    ) : RecompEvent() {
        val fraction: Float
            get() = if (total <= 0L) 0f else (current.toFloat() / total.toFloat()).coerceIn(0f, 1f)
    }

    data class Done(
        val outputPath: String,
    ) : RecompEvent()

    data class Error(
        val message: String,
    ) : RecompEvent()
}

/**
 * Parses structured JSONL progress events emitted by `ps4-recomp -json`.
 */
object BuildEventParser {
    fun parseLine(line: String): RecompEvent? {
        val trimmed = line.trim()
        if (!trimmed.startsWith("{") || !trimmed.endsWith("}")) return null
        return runCatching {
            val obj = JSONObject(trimmed)
            when (obj.optString("event", obj.optString("type", ""))) {
                "progress" -> RecompEvent.Progress(
                    stage = obj.optString("stage", "build"),
                    current = obj.optLong("current", obj.optLong("done", 0L)),
                    total = obj.optLong("total", 0L),
                    unit = obj.optString("unit", ""),
                    detail = obj.optString("detail", obj.optString("message", "")),
                )
                "done" -> RecompEvent.Done(
                    outputPath = obj.optString("binary", obj.optString("output", "")),
                )
                "error" -> RecompEvent.Error(
                    message = obj.optString("message", obj.optString("error", "Unknown build error")),
                )
                else -> null
            }
        }.getOrNull()
    }
}
