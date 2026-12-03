// SPDX-License-Identifier: GPL-2.0-or-later

package com.aegisps4.nativeapp

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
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
import androidx.compose.material.icons.filled.Memory
import androidx.compose.material.icons.filled.PlayArrow
import androidx.compose.material.icons.filled.Refresh
import androidx.compose.material.icons.filled.Tune
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.Checkbox
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.RadioButton
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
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
import com.aegisps4.nativeapp.builder.GamePatchFile
import com.aegisps4.nativeapp.builder.Ps4GameEntry
import com.aegisps4.nativeapp.builder.ToolchainStatus
import com.aegisps4.nativeapp.builder.VulkanDriverInfo
import com.aegisps4.nativeapp.dualscreen.SecondaryDisplayInfo

private val BgDark = Color(0xFF070B14)
private val CardDark = Color(0xFF111827)
private val AccentBlue = Color(0xFF38BDF8)
private val AccentGreen = Color(0xFF34D399)
private val AccentAmber = Color(0xFFFBBF24)
private val AccentRed = Color(0xFFF87171)
private val AccentViolet = Color(0xFFA78BFA)

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun AegisNativeDashboard(
    hardware: DeviceHardwareProfile,
    toolchain: ToolchainStatus,
    secondaryDisplay: SecondaryDisplayInfo?,
    drivers: List<VulkanDriverInfo>,
    activeDriverId: String,
    patchFiles: List<GamePatchFile>,
    enabledPatchesByTitle: Map<String, Set<String>>,
    gamesDirPath: String,
    games: List<Ps4GameEntry>,
    buildState: BuildUiState,
    onGamesDirChange: (String) -> Unit,
    onRescan: () -> Unit,
    onRequestStoragePermission: () -> Unit,
    onImportTurnipDriver: () -> Unit,
    onSelectDriver: (VulkanDriverInfo) -> Unit,
    onDeleteDriver: (VulkanDriverInfo) -> Unit,
    onImportPatchXml: () -> Unit,
    onTogglePatch: (titleId: String, patchName: String, enabled: Boolean) -> Unit,
    onBuildGame: (Ps4GameEntry) -> Unit,
    onCancelBuild: () -> Unit,
    onDeleteBuild: (Ps4GameEntry) -> Unit,
    onPlayGame: (Ps4GameEntry) -> Unit,
) {
    var editedPath by remember(gamesDirPath) { mutableStateOf(gamesDirPath) }
    var patchModalGame by remember { mutableStateOf<Ps4GameEntry?>(null) }

    val isBuilding = buildState.phase in setOf(
        BuildPhase.PREPARING,
        BuildPhase.ANALYZING,
        BuildPhase.LIFTING,
        BuildPhase.ASSEMBLING_LINKING,
    )

    patchModalGame?.let { game ->
        val matchingFile = patchFiles.firstOrNull { pf ->
            pf.titleIds.isEmpty() || game.titleId.uppercase() in pf.titleIds
        }
        val enabledSet = enabledPatchesByTitle[game.titleId.uppercase()].orEmpty()
        PatchSelectorDialog(
            game = game,
            patchFile = matchingFile,
            enabledPatches = enabledSet,
            onToggle = { name, checked -> onTogglePatch(game.titleId, name, checked) },
            onImportXml = onImportPatchXml,
            onDismiss = { patchModalGame = null },
        )
    }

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
                            text = "PS4 AOT ARM64 · GCN→SPIR-V Vulkan · Turnip",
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

            item {
                VulkanDriverCard(
                    drivers = drivers,
                    activeDriverId = activeDriverId,
                    patchFileCount = patchFiles.size,
                    onImportDriver = onImportTurnipDriver,
                    onSelectDriver = onSelectDriver,
                    onDeleteDriver = onDeleteDriver,
                    onImportPatchXml = onImportPatchXml,
                )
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
                val activePatchCount = enabledPatchesByTitle[game.titleId.uppercase()]?.size ?: 0
                GameLibraryCard(
                    game = game,
                    activePatchCount = activePatchCount,
                    isBuildingAny = isBuilding,
                    onPatches = { patchModalGame = game },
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
                        text = "${hardware.socModel} · ${hardware.totalRamGb} GB RAM · ${hardware.tier.buildWorkers} workers",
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
                StatusPill("GCN→SPIR-V", if (toolchain.hasRuntime) AccentViolet else AccentRed)
            }
        }
    }
}

@Composable
private fun VulkanDriverCard(
    drivers: List<VulkanDriverInfo>,
    activeDriverId: String,
    patchFileCount: Int,
    onImportDriver: () -> Unit,
    onSelectDriver: (VulkanDriverInfo) -> Unit,
    onDeleteDriver: (VulkanDriverInfo) -> Unit,
    onImportPatchXml: () -> Unit,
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
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    Icon(Icons.Default.Memory, contentDescription = null, tint = AccentViolet)
                    Text(
                        text = "GPU Vulkan / Mesa Turnip",
                        color = Color.White,
                        fontWeight = FontWeight.Bold,
                        fontSize = 14.sp,
                    )
                }
                StatusPill("$patchFileCount XML PATCHES", AccentBlue)
            }

            for (driver in drivers) {
                val selected = driver.id == activeDriverId
                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .background(
                            if (selected) Color(0xFF172554) else Color(0xFF0B1220),
                            RoundedCornerShape(10.dp),
                        )
                        .clickable { onSelectDriver(driver) }
                        .padding(horizontal = 8.dp, vertical = 4.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    RadioButton(selected = selected, onClick = { onSelectDriver(driver) })
                    Column(modifier = Modifier.weight(1f)) {
                        Text(
                            text = driver.name,
                            color = Color.White,
                            fontSize = 13.sp,
                            fontWeight = FontWeight.SemiBold,
                        )
                        Text(
                            text = "${driver.version} · ${driver.author}",
                            color = Color(0xFF94A3B8),
                            fontSize = 11.sp,
                            fontFamily = FontFamily.Monospace,
                        )
                    }
                    if (!driver.isSystem) {
                        IconButton(onClick = { onDeleteDriver(driver) }) {
                            Icon(Icons.Default.Delete, contentDescription = "Remove driver", tint = AccentRed)
                        }
                    }
                }
            }

            Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedButton(
                    onClick = onImportDriver,
                    modifier = Modifier.weight(1f),
                ) {
                    Text("Importar Turnip .zip", color = AccentViolet, fontSize = 12.sp)
                }
                OutlinedButton(
                    onClick = onImportPatchXml,
                    modifier = Modifier.weight(1f),
                ) {
                    Text("Importar Parche .xml", color = AccentBlue, fontSize = 12.sp)
                }
            }
        }
    }
}

@Composable
private fun PatchSelectorDialog(
    game: Ps4GameEntry,
    patchFile: GamePatchFile?,
    enabledPatches: Set<String>,
    onToggle: (String, Boolean) -> Unit,
    onImportXml: () -> Unit,
    onDismiss: () -> Unit,
) {
    AlertDialog(
        onDismissRequest = onDismiss,
        containerColor = Color(0xFF0F172A),
        title = {
            Text("Parches shadPS4 · ${game.titleId}", color = Color.White, fontWeight = FontWeight.Bold)
        },
        text = {
            if (patchFile == null) {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    Text(
                        text = "No hay archivo XML cargado para ${game.titleId}. Importa un parche formato shadPS4 (.xml) y luego recompila el juego.",
                        color = Color(0xFFCBD5E1),
                        fontSize = 13.sp,
                    )
                    OutlinedButton(onClick = onImportXml, modifier = Modifier.fillMaxWidth()) {
                        Text("Importar archivo .xml", color = AccentBlue)
                    }
                }
            } else {
                Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text(
                        text = "Archivo: ${patchFile.file.name} (se aplican al recompilar AOT)",
                        color = Color(0xFF94A3B8),
                        fontSize = 11.sp,
                        fontFamily = FontFamily.Monospace,
                    )
                    for (opt in patchFile.patches) {
                        val checked = opt.name in enabledPatches
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .clickable { onToggle(opt.name, !checked) },
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Checkbox(
                                checked = checked,
                                onCheckedChange = { onToggle(opt.name, it) },
                            )
                            Column {
                                Text(opt.name, color = Color.White, fontSize = 13.sp)
                                Text(
                                    text = "v${opt.appVer} · ${opt.lineCount} bytes patches",
                                    color = Color(0xFF94A3B8),
                                    fontSize = 11.sp,
                                    fontFamily = FontFamily.Monospace,
                                )
                            }
                        }
                    }
                }
            }
        },
        confirmButton = {
            TextButton(onClick = onDismiss) {
                Text("Cerrar", color = AccentBlue)
            }
        },
    )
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
    activePatchCount: Int,
    isBuildingAny: Boolean,
    onPatches: () -> Unit,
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
                Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                    if (activePatchCount > 0) {
                        StatusPill("$activePatchCount PATCH", AccentViolet)
                    }
                    StatusPill(
                        text = if (game.isBuilt) "NATIVE READY" else "NOT BUILT",
                        color = if (game.isBuilt) AccentGreen else AccentAmber,
                    )
                }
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
                    IconButton(onClick = onPatches, enabled = !isBuildingAny) {
                        Icon(Icons.Default.Tune, contentDescription = "Patches", tint = AccentViolet)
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
                        modifier = Modifier.weight(1f),
                    ) {
                        Icon(Icons.Default.Build, contentDescription = null)
                        Spacer(Modifier.width(6.dp))
                        Text("Build On-Device")
                    }
                    IconButton(onClick = onPatches, enabled = !isBuildingAny) {
                        Icon(Icons.Default.Tune, contentDescription = "Patches", tint = AccentViolet)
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
