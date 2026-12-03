// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp

import android.content.Intent
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.provider.Settings
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.collectAsState
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.lifecycle.lifecycleScope
import com.aegisps4.nativeapp.builder.HardwareProfiler
import com.aegisps4.nativeapp.builder.OnDeviceBuilder
import com.aegisps4.nativeapp.builder.Ps4GameEntry
import com.aegisps4.nativeapp.dualscreen.SecondaryDisplayInfo
import com.aegisps4.nativeapp.dualscreen.SecondaryDisplayManager
import kotlinx.coroutines.launch
import java.io.File

class MainActivity : ComponentActivity() {

    private lateinit var builder: OnDeviceBuilder
    private lateinit var secondaryDisplayManager: SecondaryDisplayManager

    private var gamesDirPath by mutableStateOf("/sdcard/PS4Games")
    private var gamesList by mutableStateOf<List<Ps4GameEntry>>(emptyList())
    private var secondaryInfo by mutableStateOf<SecondaryDisplayInfo?>(null)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        builder = OnDeviceBuilder(this)
        secondaryDisplayManager = SecondaryDisplayManager(this)
        val hardware = HardwareProfiler.inspect(this)
        val toolchain = builder.inspectToolchain()

        secondaryDisplayManager.startObserving {
            secondaryInfo = secondaryDisplayManager.inspectSecondaryDisplay()
        }
        rescanLibrary()

        setContent {
            val buildState by builder.buildState.collectAsState()
            MaterialTheme(colorScheme = darkColorScheme()) {
                AegisNativeDashboard(
                    hardware = hardware,
                    toolchain = toolchain,
                    secondaryDisplay = secondaryInfo,
                    gamesDirPath = gamesDirPath,
                    games = gamesList,
                    buildState = buildState,
                    onGamesDirChange = { gamesDirPath = it.trim() },
                    onRescan = { rescanLibrary() },
                    onRequestStoragePermission = { requestAllFilesAccess() },
                    onBuildGame = { game ->
                        lifecycleScope.launch {
                            builder.buildGameOnDevice(game, hardware.tier.buildWorkers)
                            rescanLibrary()
                        }
                    },
                    onCancelBuild = { builder.cancelActiveBuild() },
                    onDeleteBuild = { game ->
                        builder.deleteBuild(game)
                        rescanLibrary()
                    },
                    onPlayGame = { game -> launchGame(game) },
                )
            }
        }
    }

    private fun rescanLibrary() {
        gamesList = builder.scanLibraryDirectory(File(gamesDirPath))
    }

    private fun launchGame(game: Ps4GameEntry) {
        val intent = Intent(this, GameActivity::class.java).apply {
            putExtra(GameActivity.EXTRA_TITLE, game.title)
            putExtra(GameActivity.EXTRA_BUILD_DIR, game.buildDir.absolutePath)
            putExtra(GameActivity.EXTRA_APP_DIR, game.appDir.absolutePath)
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
