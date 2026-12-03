// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp

import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.provider.OpenableColumns
import android.provider.Settings
import android.widget.Toast
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.lifecycleScope
import com.aegisps4.nativeapp.builder.GamePatchFile
import com.aegisps4.nativeapp.builder.HardwareProfiler
import com.aegisps4.nativeapp.builder.OnDeviceBuilder
import com.aegisps4.nativeapp.builder.PatchKitManager
import com.aegisps4.nativeapp.builder.Ps4GameEntry
import com.aegisps4.nativeapp.builder.TurnipDriverManager
import com.aegisps4.nativeapp.builder.VulkanDriverInfo
import com.aegisps4.nativeapp.dualscreen.SecondaryDisplayInfo
import com.aegisps4.nativeapp.dualscreen.SecondaryDisplayManager
import kotlinx.coroutines.launch
import java.io.File

class MainActivity : ComponentActivity() {

    private lateinit var builder: OnDeviceBuilder
    private lateinit var driverManager: TurnipDriverManager
    private lateinit var patchManager: PatchKitManager
    private lateinit var secondaryDisplayManager: SecondaryDisplayManager

    private var gamesDirPath by mutableStateOf("/sdcard/PS4Games")
    private var gamesList by mutableStateOf<List<Ps4GameEntry>>(emptyList())
    private var driversList by mutableStateOf<List<VulkanDriverInfo>>(emptyList())
    private var activeDriverId by mutableStateOf(TurnipDriverManager.SYSTEM_DRIVER_ID)
    private var patchFiles by mutableStateOf<List<GamePatchFile>>(emptyList())
    private var enabledPatchesByTitle by mutableStateOf<Map<String, Set<String>>>(emptyMap())
    private var secondaryInfo by mutableStateOf<SecondaryDisplayInfo?>(null)

    private val pickTurnipZipLauncher =
        registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            if (uri != null) {
                importTurnipZip(uri)
            }
        }

    private val pickPatchXmlLauncher =
        registerForActivityResult(ActivityResultContracts.OpenDocument()) { uri ->
            if (uri != null) {
                importPatchXml(uri)
            }
        }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        builder = OnDeviceBuilder(this)
        driverManager = TurnipDriverManager(this)
        patchManager = PatchKitManager(this)
        secondaryDisplayManager = SecondaryDisplayManager(this)
        val hardware = HardwareProfiler.inspect(this)
        val toolchain = builder.inspectToolchain()

        secondaryDisplayManager.startObserving {
            secondaryInfo = secondaryDisplayManager.inspectSecondaryDisplay()
        }
        refreshAll()

        setContent {
            val buildState by builder.buildState.collectAsState()
            MaterialTheme(colorScheme = darkColorScheme()) {
                AegisNativeDashboard(
                    hardware = hardware,
                    toolchain = toolchain,
                    secondaryDisplay = secondaryInfo,
                    drivers = driversList,
                    activeDriverId = activeDriverId,
                    patchFiles = patchFiles,
                    enabledPatchesByTitle = enabledPatchesByTitle,
                    gamesDirPath = gamesDirPath,
                    games = gamesList,
                    buildState = buildState,
                    onGamesDirChange = { gamesDirPath = it.trim() },
                    onRescan = { refreshAll() },
                    onRequestStoragePermission = { requestAllFilesAccess() },
                    onImportTurnipDriver = {
                        pickTurnipZipLauncher.launch(arrayOf("application/zip", "application/octet-stream", "*/*"))
                    },
                    onSelectDriver = { driver ->
                        driverManager.setSelectedDriverId(driver.id)
                        activeDriverId = driver.id
                    },
                    onDeleteDriver = { driver ->
                        driverManager.deleteDriver(driver.id)
                        refreshDrivers()
                    },
                    onImportPatchXml = {
                        pickPatchXmlLauncher.launch(arrayOf("text/xml", "application/xml", "*/*"))
                    },
                    onTogglePatch = { titleId, patchName, enabled ->
                        val updated = patchManager.togglePatch(titleId, patchName, enabled)
                        enabledPatchesByTitle = enabledPatchesByTitle + (titleId.uppercase() to updated)
                    },
                    onBuildGame = { game ->
                        val patchFile = patchManager.findPatchFileForGame(game.titleId)
                        val enabled = enabledPatchesByTitle[game.titleId.uppercase()].orEmpty().toList()
                        lifecycleScope.launch {
                            builder.buildGameOnDevice(
                                game = game,
                                workers = hardware.tier.buildWorkers,
                                patchFile = patchFile?.file,
                                enabledPatches = enabled,
                            )
                            refreshGames()
                        }
                    },
                    onCancelBuild = { builder.cancelActiveBuild() },
                    onDeleteBuild = { game ->
                        builder.deleteBuild(game)
                        refreshGames()
                    },
                    onPlayGame = { game -> launchGame(game) },
                )
            }
        }
    }

    private fun refreshAll() {
        refreshDrivers()
        refreshPatches()
        refreshGames()
    }

    private fun refreshDrivers() {
        driversList = driverManager.listInstalledDrivers()
        activeDriverId = driverManager.getSelectedDriverId()
    }

    private fun refreshPatches() {
        patchFiles = patchManager.listAllPatchFiles()
    }

    private fun refreshGames() {
        val list = builder.scanLibraryDirectory(File(gamesDirPath))
        gamesList = list
        enabledPatchesByTitle = list.associate { g ->
            g.titleId.uppercase() to patchManager.getEnabledPatches(g.titleId)
        }
    }

    private fun importTurnipZip(uri: Uri) {
        val name = resolveDisplayName(uri) ?: "turnip_driver.zip"
        val imported = runCatching {
            contentResolver.openInputStream(uri)?.use { stream ->
                driverManager.importDriverZip(stream, name)
            }
        }.getOrNull()
        if (imported != null) {
            refreshDrivers()
            Toast.makeText(this, "Driver instalado: ${imported.name}", Toast.LENGTH_SHORT).show()
        } else {
            Toast.makeText(this, "No se encontró un .so Vulkan válido en el .zip", Toast.LENGTH_LONG).show()
        }
    }

    private fun importPatchXml(uri: Uri) {
        val name = resolveDisplayName(uri) ?: "game_patches.xml"
        val imported = runCatching {
            contentResolver.openInputStream(uri)?.use { stream ->
                patchManager.importPatchXml(stream, name)
            }
        }.getOrNull()
        if (imported != null) {
            refreshPatches()
            Toast.makeText(
                this,
                "Parches importados: ${imported.patches.size} (${imported.titleIds.joinToString(",")})",
                Toast.LENGTH_SHORT,
            ).show()
        } else {
            Toast.makeText(this, "XML inválido o sin nodos <Metadata> de shadPS4", Toast.LENGTH_LONG).show()
        }
    }

    private fun resolveDisplayName(uri: Uri): String? {
        return runCatching {
            contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { c ->
                if (c.moveToFirst()) c.getString(0) else null
            }
        }.getOrNull()
    }

    private fun launchGame(game: Ps4GameEntry) {
        val intent = Intent(this, GameActivity::class.java).apply {
            putExtra(GameActivity.EXTRA_TITLE, game.title)
            putExtra(GameActivity.EXTRA_BUILD_DIR, game.buildDir.absolutePath)
            putExtra(GameActivity.EXTRA_APP_DIR, game.appDir.absolutePath)
            driverManager.getActiveDriverLibraryPath()?.let { path ->
                putExtra(GameActivity.EXTRA_DRIVER_PATH, path)
            }
        }
        startActivity(intent)
    }

    private fun requestAllFilesAccess() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R && !Environment.isExternalStorageManager()) {
            val intent = Intent(
                Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                Uri.parse("package:$packageName"),
            )
            runCatching { startActivity(intent) }
        }
    }

    override fun onDestroy() {
        secondaryDisplayManager.stopObserving()
        super.onDestroy()
    }
}
