# AegisPS4-Native

**AegisPS4-Native** es una app y compilador estático AOT (**100% On-Device**) que convierte volcados de juegos de **PlayStation 4** (`eboot.bin` / `.elf`, x86-64) en librerías nativas **ARM64 ELF** (`libps4_game.so`) que se ejecutan directamente en dispositivos Android ARM64 como la **AYN Thor Pro (12 GB)** y **AYN Thor Max (16 GB)** sobre **Vulkan / Mesa Turnip**, **AAudio** y **doble pantalla (Touchpad DualShock 4 1920×943 + telemetría en vivo)**.

Basado en la arquitectura AOT x86-64 → ARM64 de [`wie-project/PS4Recomp`](https://github.com/wie-project/PS4Recomp) (`GPL-2.0-or-later`), portado de macOS/Metal a **Android ARM64 ELF PIC + Vulkan + AAudio + On-Device Builder**.

> **Aviso Legal:** AegisPS4-Native es software independiente open-source bajo licencia `GPL-2.0-or-later`, sin afiliación con Sony Interactive Entertainment. **No incluye juegos comerciales, firmware (`.sprx`) ni claves.** Utiliza únicamente volcados obtenidos legalmente de tu propia consola.

---

## Arquitectura 100% On-Device (Sin PC, Sin Termux, Sin Root)

A diferencia de un emulador JIT tradicional, AegisPS4-Native traduce el código x86-64 de PS4 a código máquina ARM64 **una sola vez (AOT)** directamente dentro del dispositivo:

1. **`libaegis_recompiler.so`** (Go `ps4-recomp --target android-arm64`, compilado estáticamente para `linux/arm64`):
   - Parsea el ELF/eboot.bin de PS4, analiza el grafo de flujo de control (CFG) y levanta las instrucciones x86-64 a ensamblador **ARM64 ELF PIC puro** (con soporte de TSO vía `ldapr`/`stlr` ARMv8.3+ y `FEAT_FlagM2` ARMv8.5-A para Snapdragon 8 Gen 2/3/8 Elite).
   - Emite el manifiesto del juego (`aegis_game_manifest.s`, ABI v1) en `.data.rel.ro` **100% en ensamblador puro**, eliminando por completo la necesidad de incluir un compilador C o headers del NDK dentro del APK.
2. **`libaegis_as.so` + `libaegis_ld.so`** (GNU `gas` y `ld` compilados con Android NDK para `aarch64-linux-android31`):
   - Ensamblan en paralelo los chunks `.s` y enlazan `libps4_game.so` con `-shared -z relro -z now -z noexecstack` y **cero relocalizaciones de texto (`NO TEXTREL`)**, cumpliendo las políticas W^X de Android 12–16.
3. **`libaegis_ps4_runtime.so`** (precompilado con Android NDK CMake):
   - Kernel Orbis OS HLE (`libkernel`, `libSceGnmDriver`, `libSceVideoOut`, `libSceAppContent`, `libScePlayGo`, `libSceNpTrophy`, `libSceJobManager`, `libSceJson2`, `libSceDiscMap`, `libScePngDec`, `libSceZlib`, `libSceUlt`, `libSceVoice`) + 3,807 símbolos shim exportados.
   - **Motor Gráfico GNM Vulkan + AMD GCN → SPIR-V (`aegis_gnm_vulkan.cpp` + `gcn_recompiler`):** procesador de comandos Liverpool PM4 (gráficos DCB/CCB + compute MEC/ASC), compilación directa de shaders AMD GCN a **SPIR-V nativo** en ARM64 (sin SPIRV-Cross ni Metal), caché persistente en disco (`.gcnspv`), caché de pipelines/render targets Vulkan y presentación directa al swapchain (`VK_KHR_android_surface` + soporte de drivers **Mesa Turnip `.zip`**).
   - **Audio & Video nativos:** **AAudio** de baja latencia con downmix 5.1/7.1 → estéreo (`libSceAudioOut`) y decodificación por hardware **Android `AMediaCodec` H.264/HEVC** (`libSceVideodec` / `libSceVideodec2`).
   - **Parches shadPS4 `.xml` integrados:** importación y activación por juego (`TitleID`) aplicados directamente durante la recompilación AOT (`--patches` / `--patch`).

---

## Verificación End-to-End Real (PS4 ELF → ARM64 `.so` + AMD GCN → SPIR-V)

El repositorio incluye validación automática en cada push mediante `qemu-aarch64 -cpu max` en GitHub Actions:
- **Recompilación CPU AOT (`hello_world.elf`):** 4,968 funciones PS4 / 172,093 instrucciones x86-64 → `libps4_game.so` ARM64 sin `TEXTREL` y ejecución nativa en `aegis-run`.
- **Recompilación GPU GCN → SPIR-V (`aegis-gnm-test`):** stream PM4 Liverpool (`SET_SH_REG` + `DISPATCH_DIRECT` + `EVENT_WRITE_EOP`) compilando shader AMD GCN real a SPIR-V nativo en ARM64, escribiendo caché persistente `.gcnspv` y señalizando el fence EOP en memoria invitada.

---

## Cómo descargar e instalar el APK en tu AYN Thor

1. Ve a la pestaña **Actions → Build AegisPS4-Native Android APK & Verify ARM64 AOT** en GitHub.
2. Descarga el artefacto **`AegisPS4-Native-debug-apk`**.
3. Instálalo en tu AYN Thor (`adb install -r app-debug.apk`).
4. Al abrir la app, pulsa **"Build On-Device"** en **PS4 OpenOrbis Hello World (Self-Test)** para validar todo el pipeline AOT en tu consola, o apunta la biblioteca a tu carpeta `/sdcard/PS4Games` con volcados descifrados (`eboot.bin` + `sce_sys/param.sfo`).

---

## Compilación manual rápida (Linux x86-64)

```bash
# 1. Recompilar ELF de PS4 a librería ARM64 Android (libps4_game.so)
go run -mod=vendor ./cmd/ps4-recomp build --target android-arm64 -o /tmp/hello_out ./hello_world.elf

# 2. Compilar el runtime portátil ARM64 y ejecutar bajo qemu-aarch64
cmake -S android/runtime -B /tmp/rt_arm64 \
  -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
  -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++
cmake --build /tmp/rt_arm64 -j$(nproc)
qemu-aarch64 -cpu max -L /usr/aarch64-linux-gnu /tmp/rt_arm64/aegis-run /tmp/hello_out
```

---

## Licencia

Distribuido bajo **GNU General Public License v2.0 or later** (`GPL-2.0-or-later`). Consulta [`LICENSE`](LICENSE).
