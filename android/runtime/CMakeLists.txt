# SPDX-License-Identifier: GPL-2.0-or-later
cmake_minimum_required(VERSION 3.22)
project(aegis_ps4_runtime C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(UPSTREAM_RT "${REPO_ROOT}/pkg/runtime")

# Collect all header directories under pkg/runtime so upstream includes resolve unchanged.
file(GLOB_RECURSE UPSTREAM_HEADERS "${UPSTREAM_RT}/*.h")
set(UPSTREAM_INC_DIRS
    "${UPSTREAM_RT}"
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

    # Upstream core HLE modules
    "${UPSTREAM_RT}/modules/libkernel/ps4_kernel_modules.c"
    "${UPSTREAM_RT}/modules/libkernel/ps4_kernel_sys.c"
    "${UPSTREAM_RT}/modules/libkernel/ps4_kernel_time.c"
    "${UPSTREAM_RT}/modules/libkernel/ps4_sysmodule.c"
    "${UPSTREAM_RT}/modules/libkernel/ps4_sysmodule_lib.c"
    "${UPSTREAM_RT}/modules/libkernel/ps4_ulobjmgr.c"
    "${UPSTREAM_RT}/modules/libScePosix/ps4_posix.c"
    "${UPSTREAM_RT}/modules/libSceRandom/ps4_random.c"
    "${UPSTREAM_RT}/modules/libSceRtc/ps4_rtc.c"
    "${UPSTREAM_RT}/modules/libSceSaveData/ps4_savedata.c"
    "${UPSTREAM_RT}/modules/libSceSystemService/ps4_settings_text.c"
    "${UPSTREAM_RT}/modules/libSceSystemService/ps4_system_service.c"
    "${UPSTREAM_RT}/modules/libSceUserService/ps4_user_service.c"
    "${UPSTREAM_RT}/modules/libSceUserService/ps4_user_service_stubs.c"
    "${UPSTREAM_RT}/modules/libSceVideoOut/ps4_present_queue.c"
    "${UPSTREAM_RT}/modules/libSceVideoOut/ps4_present_stats.c"
    "${UPSTREAM_RT}/modules/libSceVideoOut/ps4_vblank_clock.c"
    "${UPSTREAM_RT}/modules/libSceVideoOut/ps4_videoout.c"

    # AegisPS4-Native Android/Linux runtime backends
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_game_loader.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_host_android.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_vk_surface.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_audio_android.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_pad_android.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_weak_shims.c"
)

if(ANDROID)
    list(APPEND CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/aegis_jni.c")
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
    -Wno-implicit-function-declaration
    -Wno-int-conversion
)

target_link_options(aegis_ps4_runtime PRIVATE
    -Wl,-z,noexecstack
    -Wl,-z,relro
    -Wl,--export-dynamic
)

if(ANDROID)
    target_link_libraries(aegis_ps4_runtime PRIVATE
        vulkan
        aaudio
        android
        log
        dl
        m
    )
else()
    target_link_libraries(aegis_ps4_runtime PRIVATE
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
endif()
