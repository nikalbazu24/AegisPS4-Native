// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Build
import androidx.compose.material.icons.filled.Close
import androidx.compose.material.icons.filled.Delete
import androidx.compose.material.icons.filled.FolderOpen
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBar
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.aegisps4.nativeapp.builder.BuildPhase
import com.aegisps4.nativeapp.builder.BuildUiState
import com.aegisps4.nativeapp.builder.DeviceHardwareProfile
import com.aegisps4.nativeapp.builder.Ps4GameEntry
import com.aegisps4.nativeapp.builder.ToolchainStatus
import com.aegisps4.nativeapp.dualscreen.SecondaryDisplayInfo

private val BgDark = Color(0xFF070B14)
private val CardDark = Color(0xFF111827)
private val AccentBlue = Color(0xFF38BDF8)
private val AccentGreen = Color(0xFF34D399)
private val AccentAmber = Color(0xFFFBBF24)
private val AccentRed = Color(0xFFF87171)

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun AegisNativeDashboard(
    hardware: DeviceHardwareProfile,
    toolchain: ToolchainStatus,
    secondaryDisplay: SecondaryDisplayInfo?,
    gamesDirPath: String,
    games: List<Ps4GameEntry>,
    buildState: BuildUiState,
    onGamesDirChange: (String) -> Unit,
    onRescan: () -> Unit,
    onRequestStoragePermission: () -> Unit,
    onBuildGame: (Ps4GameEntry) -> Unit,
    onCancelBuild: () -> Unit,
    onDeleteBuild: (Ps4GameEntry) -> Unit,
    onPlayGame: (Ps4GameEntry) -> Unit,
) {
    var editedPath by remember(gamesDirPath) { mutableStateOf(gamesDirPath) }
    val isBuilding = buildState.phase in setOf(
        BuildPhase.PREPARING,
        BuildPhase.ANALYZING,
        BuildPhase.LIFTING,
        BuildPhase.ASSEMBLING_LINKING,
    )

    Scaffold(
        containerColor = BgDark,
        topBar = {
            TopAppBar(
                title = {
                    Column {
                        Text(
                            text = "AegisPS4 Native",
                            color = Color.White,
                            fontWeight = FontWeight.Bold,
                            fontSize = 18.sp,
                        )
                        Text(
                            text = "On-Device PS4 AOT Recompiler · ARM64 + Vulkan",
                            color = Color(0xFF94A3B8),
                            fontSize = 12.sp,
                        )
                    }
                },
                actions = {
                    IconButton(onClick = onRescan) {
                        Icon(Icons.Default.Refresh, contentDescription = "Rescan", tint = AccentBlue)
                    }
                },
                colors = TopAppBarDefaults.topAppBarColors(containerColor = Color(0xFF0B1220)),
            )
        },
    ) { innerPadding ->
        LazyColumn(
            modifier = Modifier
                .fillMaxSize()
                .padding(innerPadding),
            contentPadding = PaddingValues(16.dp),
            verticalArrangement = Arrangement.spacedBy(12.dp),
        ) {
            item {
                HardwareAndToolchainCard(hardware, toolchain, secondaryDisplay)
            }

            if (buildState.phase != BuildPhase.IDLE) {
                item {
                    BuildProgressCard(
                        state = buildState,
                        isBuilding = isBuilding,
                        onCancel = onCancelBuild,
                    )
                }
            }

            item {
                Card(
                    colors = CardDefaults.cardColors(containerColor = CardDark),
                    shape = RoundedCornerShape(16.dp),
                ) {
                    Column(modifier = Modifier.padding(14.dp)) {
                        Text(
                            text = "Carpeta de Dumps de PS4 (eboot.bin / .elf)",
                            color = Color.White,
                            fontWeight = FontWeight.SemiBold,
                            fontSize = 14.sp,
                        )
                        Spacer(Modifier.height(8.dp))
                        Row(
                            verticalAlignment = Alignment.CenterVertically,
                            horizontalArrangement = Arrangement.spacedBy(8.dp),
                        ) {
                            OutlinedTextField(
                                value = editedPath,
                                onValueChange = { editedPath = it },
                                singleLine = true,
                                modifier = Modifier.weight(1f),
                                textStyle = MaterialTheme.typography.bodySmall.copy(
                                    color = Color.White,
                                    fontFamily = FontFamily.Monospace,
                                ),
                            )
                            OutlinedButton(
                                onClick = {
                                    onGamesDirChange(editedPath)
                                    onRescan()
                                },
                            ) {
                                Icon(Icons.Default.FolderOpen, contentDescription = null, tint = AccentBlue)
                                Spacer(Modifier.width(4.dp))
                                Text("Escanear", color = AccentBlue)
                            }
                        }
                        Spacer(Modifier.height(6.dp))
                        OutlinedButton(
                            onClick = onRequestStoragePermission,
                            modifier = Modifier.fillMaxWidth(),
                        ) {
                            Text("Conceder acceso a almacenamiento (All Files Access)", color = Color(0xFFCBD5E1))
                        }
                    }
                }
            }

            item {
                Text(
                    text = "Biblioteca Nativa (${games.size})",
                    color = Color(0xFFE2E8F0),
                    fontWeight = FontWeight.Bold,
                    fontSize = 15.sp,
                    modifier = Modifier.padding(top = 4.dp),
                )
            }

            items(games, key = { it.id }) { game ->
                GameLibraryCard(
                    game = game,
                    isBuildingAny = isBuilding,
                    onBuild = { onBuildGame(game) },
                    onDelete = { onDeleteBuild(game) },
                    onPlay = { onPlayGame(game) },
                )
            }
        }
    }
}

@Composable
private fun HardwareAndToolchainCard(
    hardware: DeviceHardwareProfile,
    toolchain: ToolchainStatus,
    secondaryDisplay: SecondaryDisplayInfo?,
) {
    Card(
        colors = CardDefaults.cardColors(containerColor = CardDark),
        shape = RoundedCornerShape(16.dp),
    ) {
        Column(modifier = Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Column {
                    Text(
                        text = "${hardware.manufacturer} ${hardware.model}",
                        color = Color.White,
                        fontWeight = FontWeight.Bold,
                        fontSize = 15.sp,
                    )
                    Text(
                        text = "${hardware.socModel} · ${hardware.totalRamGb} GB RAM · ${hardware.tier.buildWorkers} build workers",
                        color = Color(0xFF94A3B8),
                        fontSize = 12.sp,
                        fontFamily = FontFamily.Monospace,
                    )
                }
                StatusPill(
                    text = if (secondaryDisplay != null) "DUAL-SCREEN" else "1 SCREEN",
                    color = if (secondaryDisplay != null) AccentGreen else Color(0xFF64748B),
                )
            }

            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                StatusPill("RECOMP", if (toolchain.hasRecompiler) AccentGreen else AccentRed)
                StatusPill("ARM64 AS", if (toolchain.hasAssembler) AccentGreen else AccentRed)
                StatusPill("ARM64 LD", if (toolchain.hasLinker) AccentGreen else AccentRed)
                StatusPill("VK RUNTIME", if (toolchain.hasRuntime) AccentGreen else AccentRed)
            }
        }
    }
}

@Composable
private fun BuildProgressCard(
    state: BuildUiState,
    isBuilding: Boolean,
    onCancel: () -> Unit,
) {
    val barColor = when (state.phase) {
        BuildPhase.SUCCEEDED -> AccentGreen
        BuildPhase.FAILED -> AccentRed
        BuildPhase.CANCELLED -> AccentAmber
        else -> AccentBlue
    }
    Card(
        colors = CardDefaults.cardColors(containerColor = Color(0xFF0F172A)),
        shape = RoundedCornerShape(16.dp),
    ) {
        Column(modifier = Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    text = "${state.activeGameTitle} · ${state.phase.name}",
                    color = Color.White,
                    fontWeight = FontWeight.Bold,
                    fontSize = 14.sp,
                )
                if (isBuilding) {
                    IconButton(onClick = onCancel) {
                        Icon(Icons.Default.Close, contentDescription = "Cancel", tint = AccentRed)
                    }
                }
            }
            LinearProgressIndicator(
                progress = { state.progressFraction },
                modifier = Modifier.fillMaxWidth(),
                color = barColor,
                trackColor = Color(0xFF1E293B),
            )
            Text(
                text = state.statusLine,
                color = Color(0xFFCBD5E1),
                fontSize = 12.sp,
                fontFamily = FontFamily.Monospace,
            )
            if (state.logs.isNotEmpty()) {
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .background(Color(0xFF060A12), RoundedCornerShape(8.dp))
                        .padding(8.dp),
                ) {
                    Text(
                        text = state.logs.takeLast(8).joinToString("\n"),
                        color = Color(0xFF93C5FD),
                        fontSize = 10.sp,
                        fontFamily = FontFamily.Monospace,
                        lineHeight = 14.sp,
                    )
                }
            }
        }
    }
}

@Composable
private fun GameLibraryCard(
    game: Ps4GameEntry,
    isBuildingAny: Boolean,
    onBuild: () -> Unit,
    onDelete: () -> Unit,
    onPlay: () -> Unit,
) {
    Card(
        colors = CardDefaults.cardColors(containerColor = CardDark),
        shape = RoundedCornerShape(16.dp),
    ) {
        Column(modifier = Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(
                        text = game.title,
                        color = Color.White,
                        fontWeight = FontWeight.Bold,
                        fontSize = 15.sp,
                    )
                    Text(
                        text = "${game.titleId} · v${game.version} · ${game.sourcePath.name}",
                        color = Color(0xFF94A3B8),
                        fontSize = 12.sp,
                        fontFamily = FontFamily.Monospace,
                    )
                }
                StatusPill(
                    text = if (game.isBuilt) "NATIVE READY" else "NOT BUILT",
                    color = if (game.isBuilt) AccentGreen else AccentAmber,
                )
            }

            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                if (game.isBuilt) {
                    Button(
                        onClick = onPlay,
                        enabled = !isBuildingAny,
                        colors = ButtonDefaults.buttonColors(containerColor = Color(0xFF0284C7)),
                        modifier = Modifier.weight(1f),
                    ) {
                        Icon(Icons.Default.PlayArrow, contentDescription = null)
                        Spacer(Modifier.width(4.dp))
                        Text("Jugar Nativo")
                    }
                    OutlinedButton(onClick = onBuild, enabled = !isBuildingAny) {
                        Icon(Icons.Default.Build, contentDescription = null, tint = AccentBlue)
                        Spacer(Modifier.width(4.dp))
                        Text("Rebuild", color = AccentBlue)
                    }
                    IconButton(onClick = onDelete, enabled = !isBuildingAny) {
                        Icon(Icons.Default.Delete, contentDescription = "Delete build", tint = AccentRed)
                    }
                } else {
                    Button(
                        onClick = onBuild,
                        enabled = !isBuildingAny,
                        colors = ButtonDefaults.buttonColors(containerColor = Color(0xFF2563EB)),
                        modifier = Modifier.fillMaxWidth(),
                    ) {
                        Icon(Icons.Default.Build, contentDescription = null)
                        Spacer(Modifier.width(6.dp))
                        Text("Build On-Device (x86-64 → ARM64 .so)")
                    }
                }
            }
        }
    }
}

@Composable
private fun StatusPill(text: String, color: Color) {
    Surface(
        color = color.copy(alpha = 0.16f),
        shape = RoundedCornerShape(999.dp),
    ) {
        Text(
            text = text,
            color = color,
            fontSize = 10.sp,
            fontWeight = FontWeight.Bold,
            fontFamily = FontFamily.Monospace,
            modifier = Modifier.padding(horizontal = 8.dp, vertical = 4.dp),
        )
    }
}
