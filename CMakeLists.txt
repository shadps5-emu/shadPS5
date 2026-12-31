# SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
# SPDX-License-Identifier: GPL-2.0-or-later

cmake_minimum_required(VERSION 3.30)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED True)
include_directories(SYSTEM "${CMAKE_CURRENT_SOURCE_DIR}/externals/boost-pfr/include")
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

if (APPLE)
    # KosmicKrisp, the Vulkan driver, needs it.
    set(CMAKE_OSX_DEPLOYMENT_TARGET 26.0 CACHE STRING "")
endif()

if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

project(shadPS5 CXX C ASM)

option(ENABLE_TESTS "Build unit tests (requires the externals/googletest submodule)" OFF)

include(CMakeDependentOption)
cmake_dependent_option(ENABLE_SYSTEM_VULKAN "Use the Mac's own Vulkan instead of building KosmicKrisp" OFF APPLE OFF)

# generate git revision information
include("${CMAKE_CURRENT_SOURCE_DIR}/externals/cmake-modules/GetGitRevisionDescription.cmake")
get_git_head_revision(GIT_REF_SPEC GIT_REV)
git_describe(GIT_DESC --always --long --dirty)
git_branch_name(GIT_BRANCH)
string(TIMESTAMP BUILD_DATE "%Y-%m-%d %H:%M:%S")

message("start git things")

# Try to get the upstream remote and branch
message("check for remote and branch")
execute_process(
  COMMAND git rev-parse --abbrev-ref --symbolic-full-name @{u}
  OUTPUT_VARIABLE GIT_REMOTE_NAME
  RESULT_VARIABLE GIT_REMOTE_RESULT
  ERROR_QUIET
  OUTPUT_STRIP_TRAILING_WHITESPACE
)

# If there's no upstream set or the command failed, check remote.pushDefault
if (GIT_REMOTE_RESULT OR GIT_REMOTE_NAME STREQUAL "")
  message(STATUS "check default push")
  execute_process(
    COMMAND git config --get remote.pushDefault
    OUTPUT_VARIABLE GIT_REMOTE_NAME
    RESULT_VARIABLE GIT_REMOTE_RESULT
    ERROR_QUIET
    OUTPUT_STRIP_TRAILING_WHITESPACE
  )
  message(STATUS "got remote: ${GIT_REMOTE_NAME}")
endif()

# If running in GitHub Actions and the above fails
if (GIT_REMOTE_RESULT OR GIT_REMOTE_NAME STREQUAL "")
  message(STATUS "check github")
  set(GIT_REMOTE_NAME "origin")

  # Retrieve environment variables
  if (DEFINED ENV{GITHUB_HEAD_REF} AND NOT "$ENV{GITHUB_HEAD_REF}" STREQUAL "")
    message(STATUS "github head ref: $ENV{GITHUB_HEAD_REF}")
    set(GITHUB_HEAD_REF "$ENV{GITHUB_HEAD_REF}")
  else()
    set(GITHUB_HEAD_REF "")
  endif()

  if (DEFINED ENV{GITHUB_REF} AND NOT "$ENV{GITHUB_REF}" STREQUAL "")
    message(STATUS "github ref: $ENV{GITHUB_REF}")
    string(REGEX REPLACE "^refs/[^/]*/" "" GITHUB_BRANCH "$ENV{GITHUB_REF}")
    string(REGEX MATCH "refs/pull/([0-9]+)/merge" MATCHED_REF "$ENV{GITHUB_REF}")
    if (MATCHED_REF)
      set(PR_NUMBER "${CMAKE_MATCH_1}")
      set(GITHUB_BRANCH "")
      message(STATUS "PR number: ${PR_NUMBER}")
    else()
      set(PR_NUMBER "")
    endif()
  else()
    set(GITHUB_BRANCH "")
    set(PR_NUMBER "")
  endif()

  if (NOT "${PR_NUMBER}" STREQUAL "" AND NOT "${GITHUB_HEAD_REF}" STREQUAL "")
    set(GIT_BRANCH "pr-${PR_NUMBER}-${GITHUB_HEAD_REF}")
  elseif (NOT "${PR_NUMBER}" STREQUAL "" AND NOT "${GITHUB_BRANCH}" STREQUAL "")
    set(GIT_BRANCH "pr-${PR_NUMBER}-${GITHUB_BRANCH}")
  elseif (NOT "${PR_NUMBER}" STREQUAL "")
    set(GIT_BRANCH "pr-${PR_NUMBER}")
  elseif ("${PR_NUMBER}" STREQUAL "" AND NOT "${GITHUB_HEAD_REF}" STREQUAL "")
    set(GIT_BRANCH "${GITHUB_HEAD_REF}")
  elseif ("${PR_NUMBER}" STREQUAL "" AND NOT "${GITHUB_BRANCH}" STREQUAL "")
    set(GIT_BRANCH "${GITHUB_BRANCH}")
  elseif ("${PR_NUMBER}" STREQUAL "" AND NOT "${GITHUB_REF}" STREQUAL "")
    set(GIT_BRANCH "${GITHUB_REF}")
  elseif("${GIT_BRANCH}" STREQUAL "")
    message(STATUS "couldn't find branch")
    set(GIT_BRANCH "detached-head")
  endif()
else()
  # Extract remote name if the output contains a remote/branch format
  string(FIND "${GIT_REMOTE_NAME}" "/" INDEX)
  if (INDEX GREATER -1)
    string(SUBSTRING "${GIT_REMOTE_NAME}" 0 "${INDEX}" GIT_REMOTE_NAME)
  elseif("${GIT_REMOTE_NAME}" STREQUAL "")
    message(STATUS "reset to origin")
    set(GIT_REMOTE_NAME "origin")
  endif()
endif()

# Get remote link
message(STATUS "getting remote link")
execute_process(
  COMMAND git config --get remote.${GIT_REMOTE_NAME}.url
  OUTPUT_VARIABLE GIT_REMOTE_URL
  OUTPUT_STRIP_TRAILING_WHITESPACE
)

# Set Version
set(EMULATOR_VERSION_MAJOR "0")
set(EMULATOR_VERSION_MINOR "0")
set(EMULATOR_VERSION_PATCH "1")

set_source_files_properties(src/dist/shadPS5.rc PROPERTIES COMPILE_DEFINITIONS "EMULATOR_VERSION_MAJOR=${EMULATOR_VERSION_MAJOR};EMULATOR_VERSION_MINOR=${EMULATOR_VERSION_MINOR};EMULATOR_VERSION_PATCH=${EMULATOR_VERSION_PATCH}")

set(APP_VERSION_NUM "${EMULATOR_VERSION_MAJOR}.${EMULATOR_VERSION_MINOR}.${EMULATOR_VERSION_PATCH}")
set(APP_VERSION "${APP_VERSION_NUM} WIP")
set(APP_IS_RELEASE false)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/src/common/scm_rev.cpp.in" "${CMAKE_CURRENT_BINARY_DIR}/src/common/scm_rev.cpp" @ONLY)

message("-- end git things, remote: ${GIT_REMOTE_NAME}, branch: ${GIT_BRANCH}, link: ${GIT_REMOTE_URL}")


set(COMMON ${CMAKE_CURRENT_BINARY_DIR}/src/common/scm_rev.cpp
           src/common/adaptive_mutex.h
           src/common/alignment.h
           src/common/arch.h
           src/common/assert.cpp
           src/common/assert.h
           src/common/bit_field.h
           src/common/div_ceil.h
           src/common/func_traits.h
           src/common/concepts.h
           src/common/decoder.cpp
           src/common/decoder.h
           src/common/elf_info.h
           src/common/enum.h
           src/common/crypto.cpp
           src/common/crypto.h
           src/common/endian.h
           src/common/error.cpp
           src/common/error.h
           src/common/hash.h
           src/common/incremental_id.h
           src/common/interval_set.h
           src/common/io_file.cpp
           src/common/io_file.h
           src/common/kraken.cpp
           src/common/kraken.h
           src/common/logging/classes.cpp
           src/common/logging/classes.h
           src/common/logging/formatter.h
           src/common/logging/log.cpp
           src/common/logging/log.h
           src/common/logging/log_file_sink.h
           src/common/lru_cache.h
           src/common/multi_level_page_table.h
           src/common/ntapi.cpp
           src/common/ntapi.h
           src/common/number_utils.cpp
           src/common/number_utils.h
           src/common/object_pool.h
           src/common/path_util.cpp
           src/common/path_util.h
           src/common/recursive_lock.cpp
           src/common/recursive_lock.h
           src/common/scm_rev.h
           src/common/scope_exit.h
           src/common/serdes.h
           src/common/sha1.h
           src/common/signal_context.cpp
           src/common/signal_context.h
           src/common/shared_first_mutex.h
           src/common/slab_heap.h
           src/common/singleton.h
           src/common/slot_vector.cpp
           src/common/slot_vector.h
           src/common/spin_lock.cpp
           src/common/spin_lock.h
           src/common/string_util.cpp
           src/common/string_literal.h
           src/common/string_util.h
           src/common/thread.cpp
           src/common/thread.h
           src/common/sx_lock.cpp
           src/common/sx_lock.h
           src/common/types.h
           src/common/unique_function.h
           src/common/va_ctx.h
)

set(CORE src/core/aerolib/aerolib.cpp
         src/core/aerolib/aerolib.h
         src/core/aerolib/aerolib.inl
         src/core/aerolib/stubs.cpp
         src/core/aerolib/stubs.h
         src/core/exception_log.cpp
         src/core/exception_log.h
         src/core/fiber_stacks.cpp
         src/core/fiber_stacks.h
         src/core/kernel/address_space.cpp
         src/core/kernel/address_space.h
         src/core/kernel/blockpool.cpp
         src/core/kernel/blockpool.h
         src/core/kernel/budget.h
         src/core/kernel/dmem_map.cpp
         src/core/kernel/dmem_map.h
         src/core/kernel/dynlib.cpp
         src/core/kernel/dynlib.h
         src/core/kernel/dynlib_hle.cpp
         src/core/kernel/errno.h
         src/core/kernel/flexible_pool.h
         src/core/kernel/aslr.h
         src/core/kernel/exec.cpp
         src/core/kernel/exec.h
         src/core/kernel/kernel.cpp
         src/core/kernel/kernel.h
         src/core/kernel/nid.h
         src/core/kernel/queue.h
         src/core/kernel/rmap_splay_tree.h
         src/core/kernel/self.cpp
         src/core/kernel/self.h
         src/core/kernel/self_patches.cpp
         src/core/kernel/self_patches.h
         src/core/kernel/splay_tree.h
         src/core/kernel/vm_map.cpp
         src/core/kernel/vm_map.h
         src/core/kernel/vm_object.h
         src/core/cpu_patches.cpp
         src/core/memory_patcher.cpp
         src/core/memory_patcher.h
         src/core/play_time.cpp
         src/core/play_time.h
         src/core/cpu_patches.h
         src/core/red_zone.cpp
         src/core/red_zone.h
         src/core/debug_state.cpp
         src/core/debug_state.h
         src/core/devtools/guest_code.cpp
         src/core/devtools/guest_code.h
         src/core/devtools/help.txt
         src/core/devtools/layer.cpp
         src/core/devtools/layer_extra.cpp
         src/core/devtools/layer.h
         src/core/devtools/widget/disassembler.cpp
         src/core/devtools/widget/disassembler.h
         src/core/devtools/widget/frame_graph.cpp
         src/core/devtools/widget/frame_graph.h
         src/core/devtools/widget/memory_map.cpp
         src/core/devtools/widget/imgui_memory_editor.h
         src/core/devtools/widget/memory_map.h
         src/core/devtools/widget/memory_search.cpp
         src/core/devtools/widget/memory_search.h
         src/core/devtools/widget/memory_viewer.cpp
         src/core/devtools/widget/memory_viewer.h
         src/core/devtools/widget/module_list.cpp
         src/core/devtools/widget/module_list.h
         src/core/devtools/widget/shader_list.cpp
         src/core/devtools/widget/shader_list.h
         src/core/emulator_settings.cpp
         src/core/emulator_settings.h
         src/core/file_format/npbind.cpp
         src/core/file_format/npbind.h
         src/core/file_format/ucp.cpp
         src/core/file_format/ucp.h
         src/core/file_format/param.cpp
         src/core/file_format/param.h
         src/core/file_format/ps5_pkg.cpp
         src/core/file_format/ps5_pkg.h
         src/core/file_format/ps5_pkg_extract.cpp
         src/core/file_format/ps5_pkg_extract.h
         src/core/file_format/ps5_pkg_image.cpp
         src/core/file_format/ps5_pkg_image.h
         src/core/file_format/ps5_pkg_keys.cpp
         src/core/file_format/ps5_pkg_keys.h
         src/core/file_sys/backends/host_fs.cpp
         src/core/file_sys/backends/host_fs.h
         src/core/file_sys/backends/pkg_fs.cpp
         src/core/file_sys/backends/pkg_fs.h
         src/core/file_sys/backends/zarchive_fs.cpp
         src/core/file_sys/backends/zarchive_fs.h
         src/core/file_sys/devices/base_device.cpp
         src/core/file_sys/devices/base_device.h
         src/core/file_sys/devices/logger.cpp
         src/core/file_sys/devices/logger.h
         src/core/file_sys/devices/nop_device.h
         src/core/file_sys/devices/random_device.cpp
         src/core/file_sys/devices/random_device.h
         src/core/file_sys/devices/srandom_device.cpp
         src/core/file_sys/devices/srandom_device.h
         src/core/file_sys/devices/urandom_device.cpp
         src/core/file_sys/devices/urandom_device.h
         src/core/file_sys/devices/zero_device.cpp
         src/core/file_sys/devices/zero_device.h
         src/core/file_sys/directories/base_directory.cpp
         src/core/file_sys/directories/base_directory.h
         src/core/file_sys/directories/normal_directory.cpp
         src/core/file_sys/directories/normal_directory.h
         src/core/file_sys/directories/pfs_directory.cpp
         src/core/file_sys/directories/pfs_directory.h
         src/core/file_sys/fs.cpp
         src/core/file_sys/fs.h
         src/core/file_sys/ifile.cpp
         src/core/file_sys/ifile.h
         src/core/ipc/ipc.cpp
         src/core/ipc/ipc.h
         src/core/libraries/error_codes.h
         src/core/libraries/host_call.h
         src/core/libraries/agc/agc.cpp
         src/core/libraries/agc/agc.h
         src/core/libraries/agc/agc_register_defaults.inc
         src/core/libraries/agc/shader_dump.cpp
         src/core/libraries/agc/shader_dump.h
         src/core/libraries/audio/audioin.cpp
         src/core/libraries/audio/audioin.h
         src/core/libraries/audio/audioin_error.h
         src/core/libraries/audio/audioout.cpp
         src/core/libraries/audio/audioout.h
         src/core/libraries/audio/audioout2.cpp
         src/core/libraries/audio/audioout2.h
         src/core/libraries/audio/audioout_backend.h
         src/core/libraries/audio/audioout_error.h
         src/core/libraries/audio/microphone.cpp
         src/core/libraries/audio/microphone.h
         src/core/libraries/audio/openal_audio_in.cpp
         src/core/libraries/audio/openal_audio_out.cpp
         src/core/libraries/audio/openal_manager.h
         src/core/libraries/audio/sdl_audio_in.cpp
         src/core/libraries/audio/sdl_audio_out.cpp
         src/core/libraries/audio/vibration_audio_out.cpp
         src/core/libraries/videoout/video_out.cpp
         src/core/libraries/videoout/video_out.h
         src/core/libraries/videoout/videoout_error.h
         src/core/libraries/kernel/aio.cpp
         src/core/libraries/kernel/aio.h
         src/core/libraries/kernel/apr.cpp
         src/core/libraries/kernel/apr.h
         src/core/libraries/kernel/equeue.cpp
         src/core/libraries/kernel/equeue.h
         src/core/libraries/kernel/file_system.cpp
         src/core/libraries/kernel/file_system.h
         src/core/libraries/kernel/kernel.cpp
         src/core/libraries/kernel/kernel.h
         src/core/libraries/kernel/memory.cpp
         src/core/libraries/kernel/memory.h
         src/core/libraries/kernel/posix_error.h
         src/core/libraries/kernel/process.cpp
         src/core/libraries/kernel/process.h
         src/core/libraries/kernel/prospero_error.h
         src/core/libraries/kernel/sync/mutex.cpp
         src/core/libraries/kernel/sync/mutex.h
         src/core/libraries/kernel/sync/semaphore.h
         src/core/libraries/kernel/threads.h
         src/core/libraries/kernel/threads/barrier.cpp
         src/core/libraries/kernel/threads/condvar.cpp
         src/core/libraries/kernel/threads/event_flag.cpp
         src/core/libraries/kernel/threads/exception.cpp
         src/core/libraries/kernel/threads/exception.h
         src/core/libraries/kernel/threads/mutex.cpp
         src/core/libraries/kernel/threads/pthread.cpp
         src/core/libraries/kernel/threads/pthread.h
         src/core/libraries/kernel/threads/pthread_attr.cpp
         src/core/libraries/kernel/threads/pthread_spec.cpp
         src/core/libraries/kernel/threads/rwlock.cpp
         src/core/libraries/kernel/threads/semaphore.cpp
         src/core/libraries/kernel/threads/sleepq.cpp
         src/core/libraries/kernel/threads/sleepq.h
         src/core/libraries/kernel/threads/spinlock.cpp
         src/core/libraries/kernel/threads/stack.cpp
         src/core/libraries/kernel/threads/stack_asm.cpp
         src/core/libraries/kernel/threads/sync_on_address.cpp
         src/core/libraries/kernel/threads/tcb.cpp
         src/core/libraries/kernel/threads/tcb.h
         src/core/libraries/kernel/threads/thread_state.cpp
         src/core/libraries/kernel/threads/thread_state.h
         src/core/libraries/kernel/time.cpp
         src/core/libraries/kernel/time.h
         src/core/libraries/libc_internal/libc_internal_ctype.cpp
         src/core/libraries/libc_internal/libc_internal_io.cpp
         src/core/libraries/libc_internal/libc_internal_memory.cpp
         src/core/libraries/libc_internal/libc_internal_str.cpp
         src/core/libraries/libc_internal/libc_internal.cpp
         src/core/libraries/libc_internal/libc_internal.h
         src/core/libraries/libs.cpp
         src/core/libraries/app_content/addcont.cpp
         src/core/libraries/app_content/addcont.h
         src/core/libraries/app_content/app_content.cpp
         src/core/libraries/app_content/app_content.h
         src/core/libraries/network/net.cpp
         src/core/libraries/network/net.h
         src/core/libraries/network/net_error.h
         src/core/libraries/network/netctl.cpp
         src/core/libraries/network/netctl.h
         src/core/libraries/np/np_common.h
         src/core/libraries/np/np_entitlement_access.cpp
         src/core/libraries/np/np_entitlement_access.h
         src/core/libraries/np/np_error.h
         src/core/libraries/np/np_game_intent.cpp
         src/core/libraries/np/np_game_intent.h
         src/core/libraries/np/np_manager.cpp
         src/core/libraries/np/np_manager.h
         src/core/libraries/np/np_trophy2.cpp
         src/core/libraries/np/np_trophy2.h
         src/core/libraries/np/np_universal_data_system.cpp
         src/core/libraries/np/np_universal_data_system.h
         src/core/libraries/np/trophies.cpp
         src/core/libraries/np/trophies.h
         src/core/libraries/np/trophy_rules.cpp
         src/core/libraries/np/trophy_rules.h
         src/core/libraries/np/trophy_ui.cpp
         src/core/libraries/np/trophy_ui.h
         src/core/libraries/sysmodule/sysmodule.cpp
         src/core/libraries/sysmodule/sysmodule.h
         src/core/libraries/sysmodule/sysmodule_error.h
         src/core/libraries/sysmodule/sysmodule_internal.cpp
         src/core/libraries/sysmodule/sysmodule_internal.h
         src/core/libraries/sysmodule/sysmodule_table.h
         src/core/libraries/save_data/savedata.cpp
         src/core/libraries/save_data/savedata.h
         src/core/libraries/save_data/savedata_error.h
         src/core/libraries/dialogs/common_dialog.cpp
         src/core/libraries/dialogs/common_dialog.h
         src/core/libraries/dialogs/error_dialog.cpp
         src/core/libraries/dialogs/error_dialog.h
         src/core/libraries/dialogs/error_dialog_ui.cpp
         src/core/libraries/dialogs/error_dialog_ui.h
         src/core/libraries/dialogs/ime.cpp
         src/core/libraries/dialogs/ime.h
         src/core/libraries/dialogs/ime_dialog.cpp
         src/core/libraries/dialogs/ime_dialog.h
         src/core/libraries/dialogs/ime_dialog_ui.cpp
         src/core/libraries/dialogs/ime_dialog_ui.h
         src/core/libraries/dialogs/message_dialog.cpp
         src/core/libraries/dialogs/message_dialog.h
         src/core/libraries/dialogs/message_dialog_ui.cpp
         src/core/libraries/dialogs/message_dialog_ui.h
         src/core/libraries/dialogs/save_data_dialog.cpp
         src/core/libraries/dialogs/save_data_dialog.h
         src/core/libraries/dialogs/save_data_dialog_ui.cpp
         src/core/libraries/dialogs/save_data_dialog_ui.h
         src/core/libraries/system_service/system_service.cpp
         src/core/libraries/system_service/system_service.h
         src/core/libraries/system_service/system_service_error.h
         src/core/libraries/ajm/ajm.cpp
         src/core/libraries/ajm/ajm.h
         src/core/libraries/ajm/ajm_batch.cpp
         src/core/libraries/ajm/ajm_batch.h
         src/core/libraries/ajm/ajm_codec.cpp
         src/core/libraries/ajm/ajm_codec.h
         src/core/libraries/ajm/ajm_error.h
         src/core/libraries/ajm/ajm_instance.cpp
         src/core/libraries/ajm/ajm_instance.h
         src/core/libraries/videodec/videodec2.cpp
         src/core/libraries/videodec/videodec2.h
         src/core/libraries/videodec/videodec2_impl.cpp
         src/core/libraries/videodec/videodec2_impl.h
         src/core/libraries/videodec/videodec_error.h
         src/core/libraries/user_service/user_service.cpp
         src/core/libraries/user_service/user_service.h
         src/core/libraries/user_service/user_service_error.h
         src/core/libraries/pad/pad.cpp
         src/core/libraries/pad/pad.h
         src/core/libraries/pad/pad_errors.h
         src/core/libraries/libs.h
         src/core/loader/elf.cpp
         src/core/loader/elf.h
         src/core/signals.cpp
         src/core/signals.h
         src/core/thread.cpp
         src/core/thread.h
         src/core/tls.cpp
         src/core/tls.h
         src/core/user_manager.cpp
         src/core/user_manager.h
         src/core/user_settings.cpp
         src/core/user_settings.h
)

set(SHADER_RECOMPILER src/shader_recompiler/backend/bindings.h
                      src/shader_recompiler/backend/spirv/emit_spirv.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv.h
                      src/shader_recompiler/backend/spirv/emit_spirv_atomic.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_barriers.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_mesh.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_bitwise_conversion.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_composite.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_context_get_set.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_convert.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_discard_frag.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_discard_frag.h
                      src/shader_recompiler/backend/spirv/emit_spirv_floating_point.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_image.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_instructions.h
                      src/shader_recompiler/backend/spirv/emit_spirv_integer.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_logical.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_ordered_count.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_quad_rect.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_ray_tracing.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_quad_rect.h
                      src/shader_recompiler/backend/spirv/emit_spirv_select.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_shared_memory.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_special.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_undefined.cpp
                      src/shader_recompiler/backend/spirv/emit_spirv_warp.cpp
                      src/shader_recompiler/backend/spirv/spirv_emit_context.cpp
                      src/shader_recompiler/backend/spirv/spirv_emit_context.h
                      src/shader_recompiler/frontend/control_flow_graph.cpp
                      src/shader_recompiler/frontend/control_flow_graph.h
                      src/shader_recompiler/frontend/copy_shader.cpp
                      src/shader_recompiler/frontend/copy_shader.h
                      src/shader_recompiler/frontend/decode.cpp
                      src/shader_recompiler/frontend/decode.h
                      src/shader_recompiler/frontend/fetch_shader.cpp
                      src/shader_recompiler/frontend/fetch_shader.h
                      src/shader_recompiler/frontend/format.cpp
                      src/shader_recompiler/frontend/hit_shader.cpp
                      src/shader_recompiler/frontend/hit_shader.h
                      src/shader_recompiler/frontend/instruction.cpp
                      src/shader_recompiler/frontend/instruction.h
                      src/shader_recompiler/frontend/instruction_text.cpp
                      src/shader_recompiler/frontend/instruction_text.h
                      src/shader_recompiler/frontend/opcodes.h
                      src/shader_recompiler/frontend/opcodes_ps5.cpp
                      src/shader_recompiler/frontend/structured_control_flow.cpp
                      src/shader_recompiler/frontend/structured_control_flow.h
                      src/shader_recompiler/frontend/tessellation.h
                      src/shader_recompiler/frontend/translate/data_share.cpp
                      src/shader_recompiler/frontend/translate/export.cpp
                      src/shader_recompiler/frontend/translate/mesh.cpp
                      src/shader_recompiler/frontend/translate/scalar_alu.cpp
                      src/shader_recompiler/frontend/translate/scalar_flow.cpp
                      src/shader_recompiler/frontend/translate/scalar_memory.cpp
                      src/shader_recompiler/frontend/translate/translate.cpp
                      src/shader_recompiler/frontend/translate/translate.h
                      src/shader_recompiler/frontend/translate/vector_alu.cpp
                      src/shader_recompiler/frontend/translate/vector_interpolation.cpp
                      src/shader_recompiler/frontend/translate/vector_memory.cpp
                      src/shader_recompiler/info.h
                      src/shader_recompiler/ir/abstract_syntax_list.cpp
                      src/shader_recompiler/ir/abstract_syntax_list.h
                      src/shader_recompiler/ir/attribute.cpp
                      src/shader_recompiler/ir/attribute.h
                      src/shader_recompiler/ir/basic_block.cpp
                      src/shader_recompiler/ir/basic_block.h
                      src/shader_recompiler/ir/breadth_first_search.h
                      src/shader_recompiler/ir/condition.h
                      src/shader_recompiler/ir/debug_print.h
                      src/shader_recompiler/ir/dominance.cpp
                      src/shader_recompiler/ir/dominance.h
                      src/shader_recompiler/ir/ir_emitter.cpp
                      src/shader_recompiler/ir/ir_emitter.h
                      src/shader_recompiler/ir/microinstruction.cpp
                      src/shader_recompiler/ir/microinstruction.h
                      src/shader_recompiler/ir/opcodes.cpp
                      src/shader_recompiler/ir/opcodes.h
                      src/shader_recompiler/ir/opcodes.inc
                      src/shader_recompiler/ir/operand_helper.h
                      src/shader_recompiler/ir/passes/constant_propagation_pass.cpp
                      src/shader_recompiler/ir/passes/constant_propogation.h
                      src/shader_recompiler/ir/passes/dead_code_elimination_pass.cpp
                      src/shader_recompiler/ir/passes/expression_elimination.h
                      src/shader_recompiler/ir/passes/flatten_extended_userdata_pass.cpp
                      src/shader_recompiler/ir/passes/hull_shader_transform.cpp
                      src/shader_recompiler/ir/passes/inject_clip_distance_attributes.cpp
                      src/shader_recompiler/ir/passes/inverse_ballot_elimination_pass.cpp
                      src/shader_recompiler/ir/passes/ir_passes.h
                      src/shader_recompiler/ir/passes/lower_buffer_format_to_raw.cpp
                      src/shader_recompiler/ir/passes/lower_hit_shader_pass.cpp
                      src/shader_recompiler/ir/passes/lower_fp64_to_fp32.cpp
                      src/shader_recompiler/ir/passes/lower_hardware_intrinsics.cpp
                      src/shader_recompiler/ir/passes/lower_mesh_lanes_pass.cpp
                      src/shader_recompiler/ir/passes/lower_movrel_pass.cpp
                      src/shader_recompiler/ir/passes/lower_phis_to_regs_pass.cpp
                      src/shader_recompiler/ir/passes/lower_user_clip_planes.cpp
                      src/shader_recompiler/ir/passes/lower_wave64_pass.cpp
                      src/shader_recompiler/ir/passes/phi_simplification_pass.cpp
                      src/shader_recompiler/ir/passes/readlane_elimination_pass.cpp
                      src/shader_recompiler/ir/passes/resource_discover_pass.cpp
                      src/shader_recompiler/ir/passes/resource_pass.h
                      src/shader_recompiler/ir/passes/resource_patching_pass.cpp
                      src/shader_recompiler/ir/passes/ring_access_elimination.cpp
                      src/shader_recompiler/ir/passes/shader_info_collection_pass.cpp
                      src/shader_recompiler/ir/passes/shared_memory_barrier_pass.cpp
                      src/shader_recompiler/ir/passes/shared_memory_simplify_pass.cpp
                      src/shader_recompiler/ir/passes/shared_memory_to_storage_pass.cpp
                      src/shader_recompiler/ir/passes/srt.h
                      src/shader_recompiler/ir/passes/ssa_repair_pass.cpp
                      src/shader_recompiler/ir/passes/ssa_rewrite_pass.cpp
                      src/shader_recompiler/ir/patch.cpp
                      src/shader_recompiler/ir/patch.h
                      src/shader_recompiler/ir/pattern_matching.h
                      src/shader_recompiler/ir/position.h
                      src/shader_recompiler/ir/post_order.cpp
                      src/shader_recompiler/ir/post_order.h
                      src/shader_recompiler/ir/program.cpp
                      src/shader_recompiler/ir/program.h
                      src/shader_recompiler/ir/reg.h
                      src/shader_recompiler/ir/reinterpret.h
                      src/shader_recompiler/ir/shared_memory.h
                      src/shader_recompiler/ir/srt_gvn_table.h
                      src/shader_recompiler/ir/ssa.h
                      src/shader_recompiler/ir/type.cpp
                      src/shader_recompiler/ir/type.h
                      src/shader_recompiler/ir/value.cpp
                      src/shader_recompiler/ir/value.h
                      src/shader_recompiler/ordered_count.h
                      src/shader_recompiler/params.h
                      src/shader_recompiler/profile.h
                      src/shader_recompiler/recompiler.cpp
                      src/shader_recompiler/recompiler.h
                      src/shader_recompiler/resource.h
                      src/shader_recompiler/runtime_info.h
                      src/shader_recompiler/specialization.h
)

set(VIDEO_CORE src/video_core/amdgpu/cb_db_extent.h
               src/video_core/amdgpu/oberon.cpp
               src/video_core/amdgpu/oberon.h
               src/video_core/amdgpu/pm4_cmds.h
               src/video_core/amdgpu/pm4_opcodes.h
               src/video_core/amdgpu/pixel_format.cpp
               src/video_core/amdgpu/pixel_format.h
               src/video_core/amdgpu/regs.h
               src/video_core/amdgpu/regs_color.h
               src/video_core/amdgpu/regs_depth.h
               src/video_core/amdgpu/regs_primitive.h
               src/video_core/amdgpu/regs_shader.h
               src/video_core/amdgpu/regs_texture.h
               src/video_core/amdgpu/regs_vertex.h
               src/video_core/amdgpu/resource.h
               src/video_core/amdgpu/shader_map.cpp
               src/video_core/amdgpu/shader_map.h
               src/video_core/amdgpu/swizzle.h
               src/video_core/amdgpu/tiling.h
               src/video_core/amdgpu/tiling_ps5.cpp
               src/video_core/amdgpu/tiling_ps5.h
               src/video_core/buffer_cache/buffer.cpp
               src/video_core/buffer_cache/buffer.h
               src/video_core/buffer_cache/buffer_cache.cpp
               src/video_core/buffer_cache/buffer_cache.h
               src/video_core/buffer_cache/fault_manager.cpp
               src/video_core/buffer_cache/fault_manager.h
               src/video_core/buffer_cache/memory_tracker.h
               src/video_core/buffer_cache/range_set.h
               src/video_core/buffer_cache/region_definitions.h
               src/video_core/buffer_cache/region_manager.h
               src/video_core/page_manager.cpp
               src/video_core/page_manager.h
               src/video_core/shader_cache_file.cpp
               src/video_core/shader_cache_file.h
               src/video_core/renderer_vulkan/host_passes/pp_pass.cpp
               src/video_core/renderer_vulkan/host_passes/pp_pass.h
               src/video_core/renderer_vulkan/oberon_to_vk.cpp
               src/video_core/renderer_vulkan/oberon_to_vk.h
               src/video_core/renderer_vulkan/vk_common.cpp
               src/video_core/renderer_vulkan/vk_common.h
               src/video_core/renderer_vulkan/vk_instance.cpp
               src/video_core/renderer_vulkan/vk_compute_pipeline.cpp
               src/video_core/renderer_vulkan/vk_compute_pipeline.h
               src/video_core/renderer_vulkan/vk_graphics_pipeline.cpp
               src/video_core/renderer_vulkan/vk_graphics_pipeline.h
               src/video_core/renderer_vulkan/vk_instance.h
               src/video_core/renderer_vulkan/vk_hit_shaders.cpp
               src/video_core/renderer_vulkan/vk_hit_shaders.h
               src/video_core/renderer_vulkan/vk_mesh_shader.cpp
               src/video_core/renderer_vulkan/vk_mesh_shader.h
               src/video_core/renderer_vulkan/vk_pipeline_cache.cpp
               src/video_core/renderer_vulkan/vk_pipeline_cache.h
               src/video_core/renderer_vulkan/vk_pipeline_common.cpp
               src/video_core/renderer_vulkan/vk_pipeline_common.h
               src/video_core/renderer_vulkan/vk_pipeline_serialization.cpp
               src/video_core/renderer_vulkan/vk_platform.cpp
               src/video_core/renderer_vulkan/vk_platform.h
               src/video_core/renderer_vulkan/vk_presenter.cpp
               src/video_core/renderer_vulkan/vk_presenter.h
               src/video_core/renderer_vulkan/vk_rasterizer.cpp
               src/video_core/renderer_vulkan/vk_rasterizer.h
               src/video_core/renderer_vulkan/vk_resource_pool.cpp
               src/video_core/renderer_vulkan/vk_resource_pool.h
               src/video_core/renderer_vulkan/vk_runtime.cpp
               src/video_core/renderer_vulkan/vk_runtime.h
               src/video_core/renderer_vulkan/vk_scheduler.cpp
               src/video_core/renderer_vulkan/vk_scheduler.h
               src/video_core/renderer_vulkan/vk_semaphore.cpp
               src/video_core/renderer_vulkan/vk_semaphore.h
               src/video_core/renderer_vulkan/vk_shader_util.cpp
               src/video_core/renderer_vulkan/vk_shader_util.h
               src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp
               src/video_core/renderer_vulkan/vk_staging_buffer_pool.h
               src/video_core/renderer_vulkan/vk_swapchain.cpp
               src/video_core/renderer_vulkan/vk_swapchain.h
               src/video_core/texture_cache/blit_helper.cpp
               src/video_core/texture_cache/blit_helper.h
               src/video_core/texture_cache/host_compatibility.cpp
               src/video_core/texture_cache/host_compatibility.h
               src/video_core/texture_cache/image.cpp
               src/video_core/texture_cache/image.h
               src/video_core/texture_cache/image_info.cpp
               src/video_core/texture_cache/image_info.h
               src/video_core/texture_cache/image_view.cpp
               src/video_core/texture_cache/image_view.h
               src/video_core/texture_cache/sampler.cpp
               src/video_core/texture_cache/sampler.h
               src/video_core/texture_cache/texture_cache.cpp
               src/video_core/texture_cache/texture_cache.h
               src/video_core/texture_cache/tile_manager.cpp
               src/video_core/texture_cache/tile_manager.h
               src/video_core/texture_cache/types.h
)

set(IMGUI src/imgui/imgui_config.h
          src/imgui/imgui_layer.h
          src/imgui/imgui_std.h
          src/imgui/imgui_texture.cpp
          src/imgui/imgui_texture.h
          src/imgui/renderer/font_data.cpp
          src/imgui/renderer/font_data.h
          src/imgui/renderer/font_stack.cpp
          src/imgui/renderer/font_stack.h
          src/imgui/renderer/imgui_core.cpp
          src/imgui/renderer/imgui_core.h
          src/imgui/renderer/imgui_impl_sdl3.cpp
          src/imgui/renderer/imgui_impl_sdl3.h
          src/imgui/renderer/imgui_impl_vulkan.cpp
          src/imgui/renderer/imgui_impl_vulkan.h
)

set(INPUT src/input/controller.cpp
          src/input/controller.h
          src/input/input_config.cpp
          src/input/input_config.h
          src/input/input_engine.cpp
          src/input/input_engine.h
          src/input/input_ids.cpp
          src/input/input_ids.h
          src/input/port_config.cpp
          src/input/port_config.h
          src/input/user_picker.cpp
          src/input/user_picker.h
)

set(EMULATOR src/command_line.cpp
             src/command_line.h
             src/emulator.cpp
             src/emulator.h
             src/main.cpp
             src/sdl_window.cpp
             src/sdl_window.h
)

if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    set(SHADPS5_WARNINGS /W4)
else()
    set(SHADPS5_WARNINGS -Wall -Wextra)
endif()

# shadPS4's shader recompiler is built without the warnings -Wall -Wextra add, as shadPS4 builds
# it without them.
if (CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    set(SHADPS4_CODE_WARNINGS /W3)
else()
    set(SHADPS4_CODE_WARNINGS -Wno-unused-parameter -Wno-unused-variable
        -Wno-unused-but-set-variable -Wno-unused-function -Wno-unused-private-field
        -Wno-unused-lambda-capture -Wno-unneeded-internal-declaration -Wno-reorder
        -Wno-reorder-ctor -Wno-sign-compare -Wno-missing-field-initializers -Wno-missing-braces
        -Wno-logical-op-parentheses -Wno-parentheses -Wno-deprecated-copy -Wno-class-memaccess
        -Wno-type-limits -Wno-implicit-fallthrough -Wno-extra -Wno-unknown-warning-option)
endif()
set_source_files_properties(${SHADER_RECOMPILER} PROPERTIES COMPILE_OPTIONS
                            "${SHADPS4_CODE_WARNINGS}")
# shadPS4's renderer, and the files that call it, are built as the recompiler is.
set(SHADPS4_RENDERER_SOURCES src/common/number_utils.cpp
                             src/core/kernel/blockpool.cpp
                             src/core/kernel/dmem_map.cpp
                             src/core/kernel/kernel.cpp
                             src/core/kernel/vm_map.cpp
                             src/video_core/amdgpu/oberon.cpp
                             src/video_core/buffer_cache/buffer.cpp
                             src/video_core/buffer_cache/buffer_cache.cpp
                             src/video_core/buffer_cache/fault_manager.cpp
                             src/video_core/page_manager.cpp
                             src/video_core/renderer_vulkan/host_passes/pp_pass.cpp
                             src/video_core/renderer_vulkan/oberon_to_vk.cpp
                             src/video_core/renderer_vulkan/vk_common.cpp
                             src/video_core/renderer_vulkan/vk_graphics_pipeline.cpp
                             src/video_core/renderer_vulkan/vk_instance.cpp
                             src/video_core/renderer_vulkan/vk_mesh_shader.cpp
                             src/video_core/renderer_vulkan/vk_pipeline_cache.cpp
                             src/video_core/renderer_vulkan/vk_pipeline_common.cpp
                             src/video_core/renderer_vulkan/vk_pipeline_serialization.cpp
                             src/video_core/renderer_vulkan/vk_presenter.cpp
                             src/video_core/renderer_vulkan/vk_rasterizer.cpp
                             src/video_core/renderer_vulkan/vk_resource_pool.cpp
                             src/video_core/renderer_vulkan/vk_runtime.cpp
                             src/video_core/renderer_vulkan/vk_scheduler.cpp
                             src/video_core/renderer_vulkan/vk_semaphore.cpp
                             src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp
                             src/video_core/texture_cache/blit_helper.cpp
                             src/video_core/texture_cache/host_compatibility.cpp
                             src/video_core/texture_cache/image.cpp
                             src/video_core/texture_cache/image_info.cpp
                             src/video_core/texture_cache/image_view.cpp
                             src/video_core/texture_cache/sampler.cpp
                             src/video_core/texture_cache/texture_cache.cpp
                             src/video_core/texture_cache/tile_manager.cpp)
set_source_files_properties(${SHADPS4_RENDERER_SOURCES} PROPERTIES COMPILE_OPTIONS
                            "${SHADPS4_CODE_WARNINGS}")

if (WIN32)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
    # Windows 10 1809, as shadPS4 targets: io_file uses CreateFileMapping2.
    add_compile_definitions(NTDDI_VERSION=0x0A000006 _WIN32_WINNT=0x0A00 WINVER=0x0A00)

    if (MSVC)
        # MSVC likes putting opinions on what people can use, disable:
        add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_DEPRECATE _SCL_SECURE_NO_WARNINGS)
    endif()
endif()

add_subdirectory(externals)
add_subdirectory(src/video_core/host_shaders)

# ImGui's settings, for Dear_ImGui and everything built with it. shadPS4 sets it on each.
target_compile_definitions(Dear_ImGui PUBLIC IMGUI_USER_CONFIG="${PROJECT_SOURCE_DIR}/src/imgui/imgui_config.h")

# ImGui's fonts, embedded as compressed arrays
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/src/imgui/renderer)

# The guest's address ranges are reserved at the same addresses on the host, so the executable
# must load above them, as in shadPS4. Linux loads it around 0x550000000000 already. For every
# target that contains core/kernel/address_space.cpp.
function(shadps5_guest_address_space target)
    if (WIN32)
        # Windows' ASLR is off, as in shadPS4: with it, the main thread's stack and the first heaps
        # go to a random address in the guest's user area, a different one each run.
        if (MSVC)
            target_link_options(${target} PRIVATE /DYNAMICBASE:NO /BASE:0x700000000000)
        else()
            target_link_options(${target} PRIVATE
                -Wl,--disable-dynamicbase -Wl,--image-base=0x700000000000)
        endif()
    elseif (APPLE AND (CMAKE_OSX_ARCHITECTURES STREQUAL "x86_64" OR
            (NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")))
        # Reserve system-managed memory space: the zerofill sections in address_space.cpp go
        # at the PS5's ranges. Newer Xcode versions dropped the classic linker.
        include(CheckLinkerFlag)
        check_linker_flag(CXX "-Wl,-ld_classic" SHADPS5_HAVE_LD_CLASSIC)
        if (SHADPS5_HAVE_LD_CLASSIC)
            target_link_options(${target} PRIVATE -Wl,-ld_classic)
        endif()
        target_link_options(${target} PRIVATE -Wl,-no_pie,-no_fixup_chains,-no_huge,-pagezero_size,0x40000,-segaddr,SYSTEM_MANAGED,0x40000,-segaddr,SYSTEM_RESERVED,0x7FFFFC000,-segaddr,USER_AREA,0x7000000000,-image_base,0x700000000000)
    endif()
endfunction()

if(NOT ENABLE_TESTS)

add_executable(shadPS5
    ${COMMON}
    ${CORE}
    ${SHADER_RECOMPILER}
    ${VIDEO_CORE}
    ${IMGUI}
    ${INPUT}
    ${EMULATOR}
)

target_include_directories(shadPS5 PRIVATE src)
target_link_libraries(shadPS5 PRIVATE spdlog::spdlog)
target_link_libraries(shadPS5 PRIVATE fmt::fmt)
target_link_libraries(shadPS5 PRIVATE CLI11::CLI11)
target_link_libraries(shadPS5 PRIVATE nlohmann_json::nlohmann_json)
target_link_libraries(shadPS5 PRIVATE tsl::robin_map ZArchive::zarchive)
target_link_libraries(shadPS5 PRIVATE libdeflate::libdeflate_static)
target_link_libraries(shadPS5 PRIVATE Boost::headers)
target_link_libraries(shadPS5 PRIVATE xbyak::xbyak)
target_link_libraries(shadPS5 PRIVATE Zydis::Zydis magic_enum::magic_enum xxHash::xxhash sirit)
target_link_libraries(shadPS5 PRIVATE SDL3::SDL3 OpenAL::OpenAL FFmpeg::ffmpeg LibAtrac9 Vulkan::Headers Dear_ImGui)
target_link_libraries(shadPS5 PRIVATE GPUOpen::VulkanMemoryAllocator)
add_dependencies(shadPS5 ImGui_Resources)
target_include_directories(shadPS5 PRIVATE ${IMGUI_RESOURCES_INCLUDE})
add_dependencies(shadPS5 host_shaders)
target_include_directories(shadPS5 PRIVATE ${HOST_SHADERS_INCLUDE})
target_compile_options(shadPS5 PRIVATE ${SHADPS5_WARNINGS})
shadps5_guest_address_space(shadPS5)


if (WIN32)
    target_sources(shadPS5 PRIVATE src/dist/shadPS5.rc)
    if (MSVC)
        # The resources provide a manifest, so exclude what the linker provides
        target_link_options(shadPS5 PRIVATE /MANIFEST:NO)
    endif()
    target_link_libraries(shadPS5 PRIVATE mincore)
endif()

install(TARGETS shadPS5 RUNTIME DESTINATION .)

# macOS has no Vulkan: the loader and the KosmicKrisp driver go next to the executable, as in
# shadPS4. sdl_window.cpp finds them there.
if (APPLE AND NOT ENABLE_SYSTEM_VULKAN)
    set(VULKAN_FILES)
    function(shadps5_vulkan_file name source)
        set(dest "${CMAKE_CURRENT_BINARY_DIR}/${name}")
        add_custom_command(OUTPUT "${dest}" DEPENDS ${ARGN}
                           COMMAND ${CMAKE_COMMAND} -E copy "${source}" "${dest}")
        set(VULKAN_FILES ${VULKAN_FILES} "${dest}" PARENT_SCOPE)
    endfunction()
    shadps5_vulkan_file(libvulkan.dylib "$<TARGET_FILE:vulkan>" vulkan)
    foreach (name libvulkan_kosmickrisp.dylib kosmickrisp_mesa_icd.json)
        set(source "${KOSMICKRISP_OUTPUT_DIR}/${name}")
        shadps5_vulkan_file(${name} "${source}" "${source}" kosmickrisp)
    endforeach()
    add_custom_target(CopyVulkanDriver DEPENDS ${VULKAN_FILES})
    add_dependencies(shadPS5 CopyVulkanDriver)
    install(FILES ${VULKAN_FILES} DESTINATION .)
endif()

else()
    enable_testing()
    add_subdirectory(tests)
endif()
