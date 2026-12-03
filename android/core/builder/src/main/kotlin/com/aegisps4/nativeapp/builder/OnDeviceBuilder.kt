// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp.builder

import android.content.Context
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.withContext
import java.io.File
import java.util.concurrent.atomic.AtomicReference

data class ToolchainStatus(
    val recompilerPath: File,
    val assemblerPath: File,
    val linkerPath: File,
    val runtimePath: File,
) {
    val hasRecompiler: Boolean get() = recompilerPath.isFile && recompilerPath.canExecute()
    val hasAssembler: Boolean get() = assemblerPath.isFile && assemblerPath.canExecute()
    val hasLinker: Boolean get() = linkerPath.isFile && linkerPath.canExecute()
    val hasRuntime: Boolean get() = runtimePath.isFile
    val isComplete: Boolean get() = hasRecompiler && hasAssembler && hasLinker && hasRuntime
}

data class Ps4GameEntry(
    val id: String,
    val title: String,
    val titleId: String,
    val version: String,
    val sourcePath: File,
    val appDir: File,
    val buildDir: File,
    val isBuilt: Boolean,
    val isDemo: Boolean = false,
)

enum class BuildPhase {
    IDLE,
    PREPARING,
    ANALYZING,
    LIFTING,
    ASSEMBLING_LINKING,
    SUCCEEDED,
    FAILED,
    CANCELLED,
}

data class BuildUiState(
    val phase: BuildPhase = BuildPhase.IDLE,
    val activeGameTitle: String = "",
    val progressFraction: Float = 0f,
    val statusLine: String = "Listo para recompilar juegos de PS4 on-device.",
    val logs: List<String> = emptyList(),
    val elapsedMs: Long = 0L,
)

/**
 * 100% On-Device PS4 AOT Port Builder.
 * Invokes bundled nativeLibraryDir binaries (`libaegis_recompiler.so`, `libaegis_as.so`,
 * `libaegis_ld.so`) to convert a PS4 ELF/eboot.bin into an ARM64 Android `libps4_game.so`.
 */
class OnDeviceBuilder(private val context: Context) {

    private val _buildState = MutableStateFlow(BuildUiState())
    val buildState: StateFlow<BuildUiState> = _buildState.asStateFlow()

    private val activeProcess = AtomicReference<Process?>(null)

    val buildsRoot: File
        get() = File(context.filesDir, "builds").apply { mkdirs() }

    val samplesRoot: File
        get() = File(context.filesDir, "samples").apply { mkdirs() }

    fun inspectToolchain(): ToolchainStatus {
        val libDir = File(context.applicationInfo.nativeLibraryDir)
        return ToolchainStatus(
            recompilerPath = File(libDir, "libaegis_recompiler.so"),
            assemblerPath = File(libDir, "libaegis_as.so"),
            linkerPath = File(libDir, "libaegis_ld.so"),
            runtimePath = File(libDir, "libaegis_ps4_runtime.so"),
        )
    }

    fun ensureDemoSampleEntry(): Ps4GameEntry? {
        val dst = File(samplesRoot, "hello_world.elf")
        if (!dst.isFile || dst.length() == 0L) {
            runCatching {
                context.assets.open("samples/hello_world.elf").use { input ->
                    dst.outputStream().use { output -> input.copyTo(output) }
                }
            }.onFailure { return null }
        }
        val buildDir = File(buildsRoot, "AEGIS_DEMO_HELLO")
        return Ps4GameEntry(
            id = "AEGIS_DEMO_HELLO",
            title = "PS4 OpenOrbis Hello World (Self-Test)",
            titleId = "AEGIS0001",
            version = "1.00",
            sourcePath = dst,
            appDir = samplesRoot,
            buildDir = buildDir,
            isBuilt = isBuildReady(buildDir),
            isDemo = true,
        )
    }

    fun scanLibraryDirectory(gamesRoot: File): List<Ps4GameEntry> {
        val results = mutableListOf<Ps4GameEntry>()
        ensureDemoSampleEntry()?.let { results += it }

        if (!gamesRoot.isDirectory) return results
        val children = gamesRoot.listFiles()?.sortedBy { it.name.lowercase() }.orEmpty()
        for (child in children) {
            if (child.isDirectory) {
                val eboot = File(child, "eboot.bin").takeIf { it.isFile }
                    ?: child.listFiles()?.firstOrNull { it.extension.equals("elf", ignoreCase = true) }
                if (eboot != null) {
                    val sfo = ParamSfoParser.parseFile(File(child, "sce_sys/param.sfo"))
                        ?: ParamSfoParser.parseFile(File(child, "param.sfo"))
                    val titleId = sfo?.titleId ?: child.name.replace(Regex("[^A-Za-z0-9_-]"), "_")
                    val buildDir = File(buildsRoot, titleId)
                    results += Ps4GameEntry(
                        id = titleId,
                        title = sfo?.title ?: child.name,
                        titleId = titleId,
                        version = sfo?.appVersion ?: "01.00",
                        sourcePath = eboot,
                        appDir = child,
                        buildDir = buildDir,
                        isBuilt = isBuildReady(buildDir),
                    )
                }
            } else if (child.extension.equals("elf", ignoreCase = true)) {
                val id = child.nameWithoutExtension.replace(Regex("[^A-Za-z0-9_-]"), "_")
                val buildDir = File(buildsRoot, id)
                results += Ps4GameEntry(
                    id = id,
                    title = child.nameWithoutExtension,
                    titleId = id.uppercase(),
                    version = "ELF",
                    sourcePath = child,
                    appDir = gamesRoot,
                    buildDir = buildDir,
                    isBuilt = isBuildReady(buildDir),
                )
            }
        }
        return results
    }

    fun isBuildReady(buildDir: File): Boolean =
        File(buildDir, "libps4_game.so").isFile && File(buildDir, "guest_image.bin").isFile

    fun deleteBuild(game: Ps4GameEntry): Boolean = game.buildDir.deleteRecursively()

    fun cancelActiveBuild() {
        activeProcess.getAndSet(null)?.destroyForcibly()
        _buildState.value = _buildState.value.copy(
            phase = BuildPhase.CANCELLED,
            statusLine = "Compilación cancelada por el usuario.",
        )
    }

    suspend fun buildGameOnDevice(
        game: Ps4GameEntry,
        workers: Int,
        patchFile: File? = null,
        enabledPatches: List<String> = emptyList(),
    ): Boolean = withContext(Dispatchers.IO) {
        val tc = inspectToolchain()
        if (!tc.isComplete) {
            val missing = buildList {
                if (!tc.hasRecompiler) add("libaegis_recompiler.so")
                if (!tc.hasAssembler) add("libaegis_as.so")
                if (!tc.hasLinker) add("libaegis_ld.so")
                if (!tc.hasRuntime) add("libaegis_ps4_runtime.so")
            }
            _buildState.value = BuildUiState(
                phase = BuildPhase.FAILED,
                activeGameTitle = game.title,
                statusLine = "Faltan binarios on-device en el APK: ${missing.joinToString(", ")}",
                logs = listOf("Toolchain incompleto en ${context.applicationInfo.nativeLibraryDir}"),
            )
            return@withContext false
        }

        val startMs = System.currentTimeMillis()
        val logs = ArrayDeque<String>(256)
        fun pushLog(line: String) {
            if (logs.size >= 200) logs.removeFirst()
            logs.addLast(line)
        }

        game.buildDir.mkdirs()
        pushLog("Iniciando compilación AOT ARM64 on-device para ${game.title}")
        pushLog("Entrada: ${game.sourcePath.absolutePath}")
        pushLog("Salida:  ${game.buildDir.absolutePath}")
        if (patchFile != null && enabledPatches.isNotEmpty()) {
            pushLog("Parches XML: ${patchFile.name} (${enabledPatches.joinToString(", ")})")
        }
        _buildState.value = BuildUiState(
            phase = BuildPhase.PREPARING,
            activeGameTitle = game.title,
            progressFraction = 0.05f,
            statusLine = "Preparando recompilador AOT ARM64 ($workers hilos)...",
            logs = logs.toList(),
        )

        val cmd = buildList {
            add(tc.recompilerPath.absolutePath)
            add("build")
            add("--target")
            add("android-arm64")
            add("-as")
            add(tc.assemblerPath.absolutePath)
            add("-ld")
            add(tc.linkerPath.absolutePath)
            add("-runtime-lib")
            add(tc.runtimePath.absolutePath)
            if (patchFile != null && patchFile.isFile && enabledPatches.isNotEmpty()) {
                add("--patches")
                add(patchFile.absolutePath)
                for (patchName in enabledPatches) {
                    add("--patch")
                    add(patchName)
                }
            }
            add("-json")
            add("-j")
            add(workers.coerceIn(1, 8).toString())
            add("-o")
            add(game.buildDir.absolutePath)
            add(game.sourcePath.absolutePath)
        }

        val process = try {
            ProcessBuilder(cmd)
                .directory(game.buildDir)
                .start()
        } catch (t: Throwable) {
            pushLog("ERROR al lanzar libaegis_recompiler.so: ${t.message}")
            _buildState.value = BuildUiState(
                phase = BuildPhase.FAILED,
                activeGameTitle = game.title,
                statusLine = "Error ejecutando recompilador: ${t.message}",
                logs = logs.toList(),
                elapsedMs = System.currentTimeMillis() - startMs,
            )
            return@withContext false
        }

        activeProcess.set(process)

        // Drain stderr (human logs) on a companion thread while parsing stdout JSONL events.
        val stderrThread = Thread {
            process.errorStream.bufferedReader().useLines { lines ->
                for (line in lines) {
                    if (line.isNotBlank()) {
                        synchronized(logs) { pushLog(line) }
                    }
                }
            }
        }.apply { start() }

        process.inputStream.bufferedReader().useLines { lines ->
            for (line in lines) {
                val ev = BuildEventParser.parseLine(line)
                if (ev != null) {
                    val elapsed = System.currentTimeMillis() - startMs
                    when (ev) {
                        is RecompEvent.Progress -> {
                            val phase = when {
                                ev.stage.contains("load", true) || ev.stage.contains("analyze", true) -> BuildPhase.ANALYZING
                                ev.stage.contains("emit", true) -> BuildPhase.LIFTING
                                ev.stage.contains("compile", true) -> BuildPhase.ASSEMBLING_LINKING
                                else -> BuildPhase.LIFTING
                            }
                            val frac = when (phase) {
                                BuildPhase.ANALYZING -> 0.15f + 0.25f * ev.fraction
                                BuildPhase.LIFTING -> 0.40f + 0.25f * ev.fraction
                                BuildPhase.ASSEMBLING_LINKING -> 0.65f + 0.33f * ev.fraction
                                else -> ev.fraction
                            }
                            val msg = if (ev.total > 0) {
                                "${ev.detail.ifBlank { ev.stage }} (${ev.current}/${ev.total} ${ev.unit})".trim()
                            } else {
                                ev.detail.ifBlank { ev.stage }
                            }
                            _buildState.value = BuildUiState(
                                phase = phase,
                                activeGameTitle = game.title,
                                progressFraction = frac.coerceIn(0.05f, 0.99f),
                                statusLine = msg,
                                logs = synchronized(logs) { logs.toList() },
                                elapsedMs = elapsed,
                            )
                        }
                        is RecompEvent.Done -> {
                            synchronized(logs) { pushLog("DONE: ${ev.outputPath}") }
                        }
                        is RecompEvent.Error -> {
                            synchronized(logs) { pushLog("ERROR: ${ev.message}") }
                        }
                    }
                } else if (line.isNotBlank()) {
                    synchronized(logs) { pushLog(line) }
                }
            }
        }

        val exitCode = process.waitFor()
        stderrThread.join(2000L)
        activeProcess.compareAndSet(process, null)
        val totalMs = System.currentTimeMillis() - startMs

        if (_buildState.value.phase == BuildPhase.CANCELLED) {
            return@withContext false
        }

        val ready = exitCode == 0 && isBuildReady(game.buildDir)
        _buildState.value = BuildUiState(
            phase = if (ready) BuildPhase.SUCCEEDED else BuildPhase.FAILED,
            activeGameTitle = game.title,
            progressFraction = if (ready) 1f else _buildState.value.progressFraction,
            statusLine = if (ready) {
                "Port nativo ARM64 listo en ${totalMs / 1000.0}s (libps4_game.so)"
            } else {
                "La compilación falló (exit=$exitCode). Revisa el registro."
            },
            logs = synchronized(logs) { logs.toList() },
            elapsedMs = totalMs,
        )
        ready
    }
}
