# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.22)
project(aegis_ps4_runtime C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(UPSTREAM_RT "${REPO_ROOT}/pkg/runtime")

# Vendored shadPS4 AMD GCN -> SPIR-V shader recompiler (pure SPIR-V, zero SPIRV-Cross/Metal)
set(GCN_BUILD_MSL OFF CACHE BOOL "" FORCE)
set(GCN_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
add_subdirectory("${REPO_ROOT}/3rdparty/gcn-recompiler" "${CMAKE_CURRENT_BINARY_DIR}/gcn-recompiler")

# Collect all header directories under pkg/runtime so upstream includes resolve unchanged.
file(GLOB_RECURSE UPSTREAM_HEADERS "${UPSTREAM_RT}/*.h")
set(UPSTREAM_INC_DIRS
    "${UPSTREAM_RT}"
    "${REPO_ROOT}/3rdparty/gcn-recompiler/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/compat"
)
foreach(_hdr ${UPSTREAM_HEADERS})
    get_filename_component(_dir "${_hdr}" DIRECTORY)
    list(APPEND UPSTREAM_INC_DIRS "${_dir}")
endforeach()
list(REMOVE_DUPLICATES UPSTREAM_INC_DIRS)

set(CORE_SOURCES
    # Upstream portable core
    "${UPSTREAM_RT}/core/ps4_game_key.c"
    "${UPSTREAM_RT}/core/ps4_game_key_current.c"
    "${UPSTREAM_RT}/core/ps4_json_object.c"
    "${UPSTREAM_RT}/core/ps4_language.c"
    "${UPSTREAM_RT}/core/ps4_log.c"
    "${UPSTREAM_RT}/core/ps4_npbind.c"
    "${UPSTREAM_RT}/core/ps4_settings_file.c"
    "${UPSTREAM_RT}/core/ps4_sfo.c"
    "${UPSTREAM_RT}/core/recomp_runtime.c"
    "${UPSTREAM_RT}/core/recomp_sse42.c"
    "${UPSTREAM_RT}/core/recomp_x87.c"

    # Upstream Orbis kernel
    "${UPSTREAM_RT}/kernel/aio/ps4_aio.c"
    "${UPSTREAM_RT}/kernel/equeue/ps4_equeue.c"
    "${UPSTREAM_RT}/kernel/memory/ps4_direct_mem.c"
    "${UPSTREAM_RT}/kernel/sync/ps4_barrier.c"
    "${UPSTREAM_RT}/kernel/sync/ps4_event_flag.c"
    "${UPSTREAM_RT}/kernel/sync/ps4_handle_table.c"
    "${UPSTREAM_RT}/kernel/sync/ps4_semaphore.c"
    "${UPSTREAM_RT}/kernel/sync/ps4_sync.c"
    "${UPSTREAM_RT}/kernel/sync/ps4_sync_objects.c"
    "${UPSTREAM_RT}/kernel/syscalls/ps4_syscalls.c"
    "${UPSTREAM_RT}/kernel/syscalls/ps4_sysctl.c"
    "${UPSTREAM_RT}/kernel/threading/ps4_pthread_attr.c"
    "${UPSTREAM_RT}/kernel/threading/ps4_signals.c"
    "${UPSTREAM_RT}/kernel/threading/ps4_stall_profile.c"
    "${UPSTREAM_RT}/kernel/threading/ps4_threading.c"
    "${UPSTREAM_RT}/kernel/vfs/ps4_datx.c"
    "${UPSTREAM_RT}/kernel/vfs/ps4_pak.c"
    "${UPSTREAM_RT}/kernel/vfs/ps4_vfs.c"

    # Upstream Orbis HLE modules (portable C)
    "${UPSTREAM_RT}/modules/libkernel/ps4_kernel_modules.c"
    "${UPSTREAM_RT}/modules/libkernel/ps4_kernel_sys.c"
    "${UPSTREAM_RT}/modules/libkernel/ps4_kernel_time.c"
    "${UPSTREAM_RT}/modules/libkernel/ps4_sysmodule.c"
    "${UPSTREAM_RT}/modules/libkernel/ps4_sysmodule_lib.c"
    "${UPSTREAM_RT}/modules/libkernel/ps4_ulobjmgr.c"
    "${UPSTREAM_RT}/modules/libSceAppContent/ps4_app_content.c"
    "${UPSTREAM_RT}/modules/libSceDiscMap/ps4_disc_map.c"
    "${UPSTREAM_RT}/modules/libSceGnmDriver/ps4_gnmdriver.c"
    "${UPSTREAM_RT}/modules/libSceGnmDriver/ps4_gnm_membudget.c"
    "${UPSTREAM_RT}/modules/libSceJobManager/ps4_job_manager.c"
    "${UPSTREAM_RT}/modules/libSceJson2/ps4_json2.c"
    "${UPSTREAM_RT}/modules/libSceNpTrophy/ps4_trophy.c"
    "${UPSTREAM_RT}/modules/libScePlayGo/ps4_playgo.c"
    "${UPSTREAM_RT}/modules/libScePosix/ps4_posix.c"
    "${UPSTREAM_RT}/modules/libSceRandom/ps4_random.c"
    "${UPSTREAM_RT}/modules/libSceRtc/ps4_rtc.c"
    "${UPSTREAM_RT}/modules/libSceSaveData/ps4_savedata.c"
    "${UPSTREAM_RT}/modules/libSceScreenShot/ps4_screenshot.c"
    "${UPSTREAM_RT}/modules/libSceSystemService/ps4_settings_text.c"
    "${UPSTREAM_RT}/modules/libSceSystemService/ps4_system_service.c"
    "${UPSTREAM_RT}/modules/libSceUlt/ps4_ult.c"
    "${UPSTREAM_RT}/modules/libSceUserService/ps4_user_service.c"
    "${UPSTREAM_RT}/modules/libSceUserService/ps4_user_service_stubs.c"
    "${UPSTREAM_RT}/modules/libSceVideoOut/ps4_present_queue.c"
    "${UPSTREAM_RT}/modules/libSceVideoOut/ps4_present_stats.c"
    "${UPSTREAM_RT}/modules/libSceVideoOut/ps4_vblank_clock.c"
    "${UPSTREAM_RT}/modules/libSceVideoOut/ps4_videoout.c"
    "${UPSTREAM_RT}/modules/libSceVoice/ps4_voice.c"

    # AegisPS4-Native Android/Linux ARM64 runtime backends
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_game_loader.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_host_android.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_vk_surface.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_gnm_vulkan.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_audio_android.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_videodec_android.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_pad_android.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_weak_shims.c"
)

if(ANDROID)
    # Android NDK ships libz & libmediandk natively on API 31+
    list(APPEND CORE_SOURCES
        "${UPSTREAM_RT}/modules/libScePngDec/ps4_pngdec.c"
        "${UPSTREAM_RT}/modules/libSceZlib/ps4_zlib.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_jni.c"
    )
endif()

add_library(aegis_ps4_runtime SHARED ${CORE_SOURCES})

target_include_directories(aegis_ps4_runtime PRIVATE ${UPSTREAM_INC_DIRS})

target_compile_options(aegis_ps4_runtime PRIVATE
    -O2
    -march=armv8.2-a+crypto
    -ffp-contract=off
    -fPIC
    -include "${CMAKE_CURRENT_SOURCE_DIR}/include/aegis_platform_compat.h"
    -Wno-unused-parameter
    -Wno-unused-function
    -Wno-missing-field-initializers
    -Wno-sign-compare
    $<$<COMPILE_LANGUAGE:C>:-Wno-implicit-function-declaration>
    $<$<COMPILE_LANGUAGE:C>:-Wno-int-conversion>
)

target_link_options(aegis_ps4_runtime PRIVATE
    -Wl,-z,noexecstack
    -Wl,-z,relro
    -Wl,--export-dynamic
)

if(ANDROID)
    target_link_libraries(aegis_ps4_runtime PRIVATE
        gcn_recompiler
        vulkan
        aaudio
        mediandk
        android
        log
        z
        dl
        m
    )
else()
    target_link_libraries(aegis_ps4_runtime PRIVATE
        gcn_recompiler
        pthread
        dl
        m
    )

    add_executable(aegis-run "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_cli_runner.c")
    target_include_directories(aegis-run PRIVATE ${UPSTREAM_INC_DIRS})
    target_compile_options(aegis-run PRIVATE
        -O2
        -include "${CMAKE_CURRENT_SOURCE_DIR}/include/aegis_platform_compat.h"
    )
    target_link_libraries(aegis-run PRIVATE aegis_ps4_runtime pthread dl m)
    set_target_properties(aegis-run PROPERTIES
        BUILD_RPATH "$ORIGIN"
        INSTALL_RPATH "$ORIGIN"
    )

    add_executable(aegis-gnm-test "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_gnm_selftest.cpp")
    target_include_directories(aegis-gnm-test PRIVATE ${UPSTREAM_INC_DIRS})
    target_compile_options(aegis-gnm-test PRIVATE
        -O2
        -include "${CMAKE_CURRENT_SOURCE_DIR}/include/aegis_platform_compat.h"
    )
    target_link_libraries(aegis-gnm-test PRIVATE aegis_ps4_runtime gcn_recompiler pthread dl m)
    set_target_properties(aegis-gnm-test PROPERTIES
        BUILD_RPATH "$ORIGIN"
        INSTALL_RPATH "$ORIGIN"
    )
endif()
