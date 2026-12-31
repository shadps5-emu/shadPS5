# SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
# SPDX-License-Identifier: GPL-2.0-or-later

include(GoogleTest)

# libSceAudioOut, in GAME_CODE_SOURCES, plays through SDL or OpenAL, and libSceAudioIn records through them.
# libSceVideodec2 and libSceAjm, there too, decode with FFmpeg, and the last with LibAtrac9.
link_libraries(SDL3::SDL3 OpenAL::OpenAL FFmpeg::ffmpeg LibAtrac9 magic_enum::magic_enum)

set(TEST_TARGETS
    shadps5_log_test
    shadps5_path_util_test
    shadps5_cli_test
    shadps5_emulator_settings_test
    shadps5_ipc_test
    shadps5_param_test
    shadps5_file_sys_test
    shadps5_address_space_test
    shadps5_elf_test
    shadps5_memory_test
    shadps5_kernel_memory_test
    shadps5_dynlib_test
    shadps5_sysmodule_test
    shadps5_save_data_test
    shadps5_np_test
    shadps5_system_test
    shadps5_user_service_test
    shadps5_libc_internal_test
    shadps5_message_dialog_test
    shadps5_pad_test
    shadps5_pthread_test
    shadps5_time_test
    shadps5_signals_test
    shadps5_tls_test
    shadps5_agc_test
    shadps5_apr_test
    shadps5_equeue_test
    shadps5_ajm_test
    shadps5_audio_test
    shadps5_videodec2_test
    shadps5_videoout_test
    shadps5_presenter_test
    shadps5_shader_test
)

# The guest's address space, and what it needs.
set(ADDRESS_SPACE_SOURCES
    ${CMAKE_SOURCE_DIR}/src/common/spin_lock.cpp
    ${CMAKE_SOURCE_DIR}/src/core/kernel/address_space.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/param.cpp
)

# The memory manager, on the guest's address space.
set(MEMORY_MANAGER_SOURCES
    ${CMAKE_SOURCE_DIR}/src/common/sx_lock.cpp
    ${CMAKE_SOURCE_DIR}/src/core/kernel/blockpool.cpp
    ${CMAKE_SOURCE_DIR}/src/core/kernel/dmem_map.cpp
    ${CMAKE_SOURCE_DIR}/src/core/kernel/kernel.cpp
    ${CMAKE_SOURCE_DIR}/src/core/kernel/vm_map.cpp
)

# Every test program needs the log, and the log reads the emulator settings. path_util finds
# games through the file system, which needs the file helpers, and maps files with the memory
# manager.
set(SETTINGS_AND_LOG_SOURCES
    ${CMAKE_BINARY_DIR}/src/common/scm_rev.cpp
    ${CMAKE_SOURCE_DIR}/src/common/assert.cpp
    ${CMAKE_SOURCE_DIR}/src/common/error.cpp
    ${CMAKE_SOURCE_DIR}/src/common/io_file.cpp
    ${CMAKE_SOURCE_DIR}/src/common/logging/classes.cpp
    ${CMAKE_SOURCE_DIR}/src/common/logging/log.cpp
    ${CMAKE_SOURCE_DIR}/src/common/ntapi.cpp
    ${CMAKE_SOURCE_DIR}/src/common/path_util.cpp
    ${CMAKE_SOURCE_DIR}/src/common/string_util.cpp
    ${CMAKE_SOURCE_DIR}/src/common/thread.cpp
    ${CMAKE_SOURCE_DIR}/src/core/emulator_settings.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/backends/host_fs.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/backends/pkg_fs.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/backends/zarchive_fs.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/devices/base_device.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/devices/logger.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/devices/random_device.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/devices/srandom_device.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/devices/urandom_device.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/devices/zero_device.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/directories/base_directory.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/directories/normal_directory.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/directories/pfs_directory.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/fs.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/ifile.cpp
    ${CMAKE_SOURCE_DIR}/src/common/crypto.cpp
    ${CMAKE_SOURCE_DIR}/src/common/kraken.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/npbind.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/ucp.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/ps5_pkg.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/ps5_pkg_extract.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/ps5_pkg_image.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/ps5_pkg_keys.cpp
    ${ADDRESS_SPACE_SOURCES}
    ${MEMORY_MANAGER_SOURCES}
)


set(LOG_TEST_SOURCES
    # Under test, with what it needs
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_log.cpp
)

add_executable(shadps5_log_test ${LOG_TEST_SOURCES})
target_link_libraries(shadps5_log_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt)


set(PATH_UTIL_TEST_SOURCES
    # Under test (path_util.cpp), with what it needs
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_path_util.cpp
)

add_executable(shadps5_path_util_test ${PATH_UTIL_TEST_SOURCES})
target_link_libraries(shadps5_path_util_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt)


set(CLI_TEST_SOURCES
    # Under test
    ${CMAKE_SOURCE_DIR}/src/command_line.cpp

    # Needed by command_line
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_cli.cpp
)

add_executable(shadps5_cli_test ${CLI_TEST_SOURCES})
target_link_libraries(shadps5_cli_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt CLI11::CLI11)


set(EMULATOR_SETTINGS_TEST_SOURCES
    # Under test (emulator_settings.cpp), with what it needs
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_emulator_settings.cpp
)

add_executable(shadps5_emulator_settings_test ${EMULATOR_SETTINGS_TEST_SOURCES})
target_link_libraries(shadps5_emulator_settings_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt)


set(IPC_TEST_SOURCES
    # Under test
    ${CMAKE_SOURCE_DIR}/src/core/ipc/ipc.cpp

    # Needed by ipc
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_ipc.cpp
)

add_executable(shadps5_ipc_test ${IPC_TEST_SOURCES})
target_link_libraries(shadps5_ipc_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt)


set(PARAM_TEST_SOURCES
    # Under test
    ${CMAKE_SOURCE_DIR}/src/core/file_format/param.cpp

    # Needed by param
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_param.cpp
)

add_executable(shadps5_param_test ${PARAM_TEST_SOURCES})
target_link_libraries(shadps5_param_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt)
target_compile_definitions(shadps5_param_test PRIVATE
    SHADPS5_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")


# Loading and running the game's code: the modules, the linker, the HLE libraries, the CPU patches
# and the signal handlers, which need each other.
set(GAME_CODE_SOURCES
    ${CMAKE_SOURCE_DIR}/src/common/decoder.cpp
    ${CMAKE_SOURCE_DIR}/src/common/signal_context.cpp
    ${CMAKE_SOURCE_DIR}/src/core/aerolib/aerolib.cpp
    ${CMAKE_SOURCE_DIR}/src/core/aerolib/stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cpu_patches.cpp
    ${CMAKE_SOURCE_DIR}/src/core/memory_patcher.cpp
    ${CMAKE_SOURCE_DIR}/src/core/play_time.cpp
    ${CMAKE_SOURCE_DIR}/src/core/debug_state.cpp
    ${CMAKE_SOURCE_DIR}/src/core/exception_log.cpp
    ${CMAKE_SOURCE_DIR}/src/core/red_zone.cpp
    ${CMAKE_SOURCE_DIR}/src/core/fiber_stacks.cpp
    ${CMAKE_SOURCE_DIR}/src/core/kernel/dynlib.cpp
    ${CMAKE_SOURCE_DIR}/src/core/kernel/dynlib_hle.cpp
    ${CMAKE_SOURCE_DIR}/src/core/kernel/exec.cpp
    ${CMAKE_SOURCE_DIR}/src/core/kernel/self.cpp
    ${CMAKE_SOURCE_DIR}/src/core/kernel/self_patches.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/aio.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/apr.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/equeue.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/file_system.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/kernel.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/memory.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/process.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/sync/mutex.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/barrier.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/condvar.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/event_flag.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/exception.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/mutex.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/pthread.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/pthread_attr.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/pthread_spec.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/rwlock.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/semaphore.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/sleepq.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/spinlock.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/stack.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/stack_asm.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/sync_on_address.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/tcb.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/thread_state.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/time.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/libc_internal/libc_internal.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/libc_internal/libc_internal_ctype.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/libc_internal/libc_internal_io.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/libc_internal/libc_internal_memory.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/libc_internal/libc_internal_str.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/libs.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/audio/audioin.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/audio/audioout.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/audio/audioout2.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/audio/microphone.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/audio/openal_audio_in.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/audio/openal_audio_out.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/audio/sdl_audio_in.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/audio/sdl_audio_out.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/audio/vibration_audio_out.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/agc/agc.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/agc/shader_dump.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/amdgpu/oberon.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/amdgpu/shader_map.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/sysmodule/sysmodule.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/sysmodule/sysmodule_internal.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/network/net.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/network/netctl.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/app_content/addcont.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/app_content/app_content.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/np/np_entitlement_access.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/np/np_game_intent.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/np/np_manager.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/np/np_trophy2.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/np/np_universal_data_system.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/np/trophies.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/np/trophy_rules.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/save_data/savedata.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/common_dialog.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/error_dialog.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/ime.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/ime_dialog.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/message_dialog.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/save_data_dialog.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/system_service/system_service.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/ajm/ajm.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/ajm/ajm_batch.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/ajm/ajm_codec.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/ajm/ajm_instance.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/videodec/videodec2.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/videodec/videodec2_impl.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/user_service/user_service.cpp
    ${CMAKE_SOURCE_DIR}/src/core/user_manager.cpp
    ${CMAKE_SOURCE_DIR}/src/core/user_settings.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/pad/pad.cpp
    ${CMAKE_SOURCE_DIR}/src/input/controller.cpp
    ${CMAKE_SOURCE_DIR}/src/input/input_config.cpp
    ${CMAKE_SOURCE_DIR}/src/input/input_engine.cpp
    ${CMAKE_SOURCE_DIR}/src/input/input_ids.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/videoout/video_out.cpp
    ${CMAKE_SOURCE_DIR}/src/core/loader/elf.cpp
    ${MEMORY_MANAGER_SOURCES}
    ${CMAKE_SOURCE_DIR}/src/core/signals.cpp
    ${CMAKE_SOURCE_DIR}/src/core/thread.cpp
    ${CMAKE_SOURCE_DIR}/src/core/tls.cpp
)

# The window and the presenter, with ImGui and the devtools they draw.
list(TRANSFORM IMGUI PREPEND ${CMAKE_SOURCE_DIR}/ OUTPUT_VARIABLE IMGUI_SOURCES)
# The presenter's host shaders, compiled to SPIR-V headers.
function(shadps5_host_shaders target)
    add_dependencies(${target} host_shaders)
    target_include_directories(${target} PRIVATE ${HOST_SHADERS_INCLUDE})
endfunction()

function(shadps5_imgui target)
    add_dependencies(${target} ImGui_Resources)
    target_include_directories(${target} PRIVATE ${IMGUI_RESOURCES_INCLUDE})
endfunction()
# The shader recompiler, built once for the tests that compile shaders, and what its passes
# need: the game code's signals and decoder, which each test brings.
list(TRANSFORM SHADER_RECOMPILER PREPEND ${CMAKE_SOURCE_DIR}/ OUTPUT_VARIABLE SHADER_RECOMPILER_SOURCES)
set_source_files_properties(${SHADER_RECOMPILER_SOURCES} PROPERTIES COMPILE_OPTIONS
                            "${SHADPS4_CODE_WARNINGS}")
add_library(shadps5_test_recompiler STATIC
    ${SHADER_RECOMPILER_SOURCES}
    ${CMAKE_SOURCE_DIR}/src/video_core/amdgpu/pixel_format.cpp
)
target_include_directories(shadps5_test_recompiler PRIVATE
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(shadps5_test_recompiler PRIVATE spdlog::spdlog fmt::fmt sirit
                      nlohmann_json::nlohmann_json tsl::robin_map xbyak::xbyak Zydis::Zydis
                      magic_enum::magic_enum xxHash::xxhash Boost::headers)

# The rasterizer, for the tests without one: the GPU and the memory manager call it. Linked
# last, so the tests with the rasterizer use their own.
add_library(shadps5_rasterizer_stub STATIC ${CMAKE_CURRENT_SOURCE_DIR}/stubs/rasterizer.cpp)
target_include_directories(shadps5_rasterizer_stub PRIVATE ${CMAKE_SOURCE_DIR}/src)

# The rasterizer, which compiles a draw's shaders on the presenter's device, with its caches,
# scheduler and host passes, as in shadPS4. Link shadps5_test_recompiler, sirit and VMA.
set(RASTERIZER_SOURCES
    ${CMAKE_SOURCE_DIR}/src/common/number_utils.cpp
    ${CMAKE_SOURCE_DIR}/src/common/recursive_lock.cpp
    ${CMAKE_SOURCE_DIR}/src/common/slot_vector.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/amdgpu/tiling_ps5.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/buffer_cache/buffer.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/buffer_cache/buffer_cache.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/buffer_cache/fault_manager.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/page_manager.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/shader_cache_file.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/host_passes/pp_pass.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/oberon_to_vk.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_compute_pipeline.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_graphics_pipeline.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_hit_shaders.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_mesh_shader.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_pipeline_cache.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_pipeline_common.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_pipeline_serialization.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_resource_pool.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_runtime.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_scheduler.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_semaphore.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_staging_buffer_pool.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/texture_cache/blit_helper.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/texture_cache/host_compatibility.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/texture_cache/image.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/texture_cache/image_info.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/texture_cache/image_view.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/texture_cache/sampler.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/texture_cache/texture_cache.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/texture_cache/tile_manager.cpp
)
list(TRANSFORM SHADPS4_RENDERER_SOURCES PREPEND ${CMAKE_SOURCE_DIR}/
     OUTPUT_VARIABLE TEST_SHADPS4_RENDERER_SOURCES)
set_source_files_properties(
    ${TEST_SHADPS4_RENDERER_SOURCES}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_shader_translate.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/test_rasterizer.cpp
    PROPERTIES COMPILE_OPTIONS "${SHADPS4_CODE_WARNINGS}")

# The shader recompiler's decoder, for the shader list's instructions.
set(SHADER_DECODER_SOURCES
    ${CMAKE_SOURCE_DIR}/src/shader_recompiler/frontend/decode.cpp
    ${CMAKE_SOURCE_DIR}/src/shader_recompiler/frontend/format.cpp
    ${CMAKE_SOURCE_DIR}/src/shader_recompiler/frontend/instruction.cpp
    ${CMAKE_SOURCE_DIR}/src/shader_recompiler/frontend/instruction_text.cpp
    ${CMAKE_SOURCE_DIR}/src/shader_recompiler/frontend/opcodes_ps5.cpp
)

set(PRESENT_SOURCES
    ${RASTERIZER_SOURCES}
    ${CMAKE_SOURCE_DIR}/src/sdl_window.cpp
    ${CMAKE_SOURCE_DIR}/src/input/port_config.cpp
    ${CMAKE_SOURCE_DIR}/src/input/user_picker.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/layer.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/layer_extra.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/frame_graph.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/guest_code.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/disassembler.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/memory_map.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/memory_search.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/memory_viewer.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/module_list.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/shader_list.cpp
    ${SHADER_DECODER_SOURCES}
    ${IMGUI_SOURCES}
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/save_data_dialog_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/np/trophy_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_common.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_instance.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_platform.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/error_dialog_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/ime_dialog_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/message_dialog_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_presenter.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_shader_util.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_swapchain.cpp
)

set(FILE_SYS_TEST_SOURCES
    # Under test: the file system (in SETTINGS_AND_LOG_SOURCES) and Emulator::Run
    ${GAME_CODE_SOURCES}
    ${CMAKE_SOURCE_DIR}/src/emulator.cpp
    ${PRESENT_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_file_sys.cpp
)

add_executable(shadps5_file_sys_test ${FILE_SYS_TEST_SOURCES})
target_link_libraries(shadps5_file_sys_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers
    SDL3::SDL3 Vulkan::Headers Dear_ImGui shadps5_test_recompiler sirit
    GPUOpen::VulkanMemoryAllocator)
shadps5_imgui(shadps5_file_sys_test)
shadps5_host_shaders(shadps5_file_sys_test)


set(ADDRESS_SPACE_TEST_SOURCES
    # Under test, with what it needs
    ${SETTINGS_AND_LOG_SOURCES}
    ${ADDRESS_SPACE_SOURCES}

    # Tests
    test_address_space.cpp
)

add_executable(shadps5_address_space_test ${ADDRESS_SPACE_TEST_SOURCES})
target_link_libraries(shadps5_address_space_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)



set(ELF_TEST_SOURCES
    # Under test
    ${CMAKE_SOURCE_DIR}/src/core/loader/elf.cpp

    # Needed by the loader: reading through the file system, from folders and archives
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_elf.cpp
)

add_executable(shadps5_elf_test ${ELF_TEST_SOURCES})
target_link_libraries(shadps5_elf_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt)


set(MEMORY_TEST_SOURCES
    # Under test, with what it needs
    ${MEMORY_MANAGER_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_memory.cpp
)

add_executable(shadps5_memory_test ${MEMORY_TEST_SOURCES})
target_link_libraries(shadps5_memory_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)


set(KERNEL_MEMORY_TEST_SOURCES
    # Under test: libkernel's memory functions, with what they need
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # The devtools' memory map, memory viewer and disassembler
    ${CMAKE_SOURCE_DIR}/src/core/devtools/guest_code.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/disassembler.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/memory_map.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/memory_search.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/memory_viewer.cpp

    # Tests
    test_kernel_memory.cpp
)

add_executable(shadps5_kernel_memory_test ${KERNEL_MEMORY_TEST_SOURCES})
target_link_libraries(shadps5_kernel_memory_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers
    Dear_ImGui)


set(DYNLIB_TEST_SOURCES
    # Under test: execve and the dynamic linker, with what they need
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # The module list, which the linker adds to, and the disassembler, which reads its modules
    ${CMAKE_SOURCE_DIR}/src/core/devtools/guest_code.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/disassembler.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/module_list.cpp

    # Tests
    test_dynlib.cpp
)

add_executable(shadps5_dynlib_test ${DYNLIB_TEST_SOURCES})
target_link_libraries(shadps5_dynlib_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers Dear_ImGui)


set(SYSMODULE_TEST_SOURCES
    # Under test: libSceSysmodule, and the system modules a game needs, with what they need
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_sysmodule.cpp
)

add_executable(shadps5_sysmodule_test ${SYSMODULE_TEST_SOURCES})
target_link_libraries(shadps5_sysmodule_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

# libSceSaveData, and the user's saves on the host
set(SAVE_DATA_TEST_SOURCES
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_save_data.cpp
    test_save_data_dialog.cpp
)

add_executable(shadps5_save_data_test ${SAVE_DATA_TEST_SOURCES})
target_link_libraries(shadps5_save_data_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

# libSceNpUniversalDataSystem's events and libSceNpTrophy2
set(NP_TEST_SOURCES
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_net.cpp
    test_np.cpp
    test_trophies.cpp
)

add_executable(shadps5_np_test ${NP_TEST_SOURCES})
target_link_libraries(shadps5_np_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

# libSceSystemService and libSceCommonDialog
set(SYSTEM_TEST_SOURCES
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_system.cpp
)

add_executable(shadps5_system_test ${SYSTEM_TEST_SOURCES})
target_link_libraries(shadps5_system_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

# libSceUserService and the users it lists
set(USER_SERVICE_TEST_SOURCES
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_user_service.cpp
)

add_executable(shadps5_user_service_test ${USER_SERVICE_TEST_SOURCES})
target_link_libraries(shadps5_user_service_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

# libSceLibcInternal, as the modules that import it see it
set(LIBC_INTERNAL_TEST_SOURCES
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_libc_internal.cpp
    test_libc_kernel.cpp
)

add_executable(shadps5_libc_internal_test ${LIBC_INTERNAL_TEST_SOURCES})
target_link_libraries(shadps5_libc_internal_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

# libkernel's APR file reads
set(APR_TEST_SOURCES
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_apr.cpp
)

add_executable(shadps5_apr_test ${APR_TEST_SOURCES})
target_link_libraries(shadps5_apr_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

# libSceMsgDialog and its window
set(MESSAGE_DIALOG_TEST_SOURCES
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/error_dialog_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/ime_dialog_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/dialogs/message_dialog_ui.cpp
    stubs/gamepad_capture.cpp

    # Tests
    test_message_dialog.cpp
)

add_executable(shadps5_message_dialog_test ${MESSAGE_DIALOG_TEST_SOURCES})
target_link_libraries(shadps5_message_dialog_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers
    Vulkan::Headers Dear_ImGui)

# libScePad, and the window's bindings that drive it
set(PAD_TEST_SOURCES
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_pad.cpp
)

add_executable(shadps5_pad_test ${PAD_TEST_SOURCES})
target_link_libraries(shadps5_pad_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)


set(PTHREAD_TEST_SOURCES
    # Under test: the threads, their mutexes, condition variables, rwlocks and keys, and the time
    # functions, with what they need
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_pthread.cpp
)

add_executable(shadps5_pthread_test ${PTHREAD_TEST_SOURCES})
target_link_libraries(shadps5_pthread_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)


set(TIME_TEST_SOURCES
    # Under test: the time functions, with what they need
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_time.cpp
)

add_executable(shadps5_time_test ${TIME_TEST_SOURCES})
target_link_libraries(shadps5_time_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

set(SIGNALS_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_signals.cpp
)

add_executable(shadps5_signals_test ${SIGNALS_TEST_SOURCES})
target_link_libraries(shadps5_signals_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

set(TLS_TEST_SOURCES
    # Under test, with what it needs: InitializeTLS sets the guest thread's TCB
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_tls.cpp
)

add_executable(shadps5_tls_test ${TLS_TEST_SOURCES})
target_link_libraries(shadps5_tls_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

set(AGC_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_agc.cpp
    test_oberon.cpp
)

add_executable(shadps5_agc_test ${AGC_TEST_SOURCES})
target_link_libraries(shadps5_agc_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

set(EQUEUE_TEST_SOURCES
    # Under test: the event queues, with what they need
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_equeue.cpp
)

add_executable(shadps5_equeue_test ${EQUEUE_TEST_SOURCES})
target_link_libraries(shadps5_equeue_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

set(AUDIO_TEST_SOURCES
    # Under test: libSceAudioIn and libSceAudioOut on SDL's dummy and disk drivers and OpenAL's wave writer, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_audio.cpp
)

add_executable(shadps5_audio_test ${AUDIO_TEST_SOURCES})
target_link_libraries(shadps5_audio_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

set(AJM_TEST_SOURCES
    # Under test: libSceAjm, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_ajm.cpp
)

add_executable(shadps5_ajm_test ${AJM_TEST_SOURCES})
target_link_libraries(shadps5_ajm_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

set(VIDEODEC2_TEST_SOURCES
    # Under test: libSceVideodec2, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_videodec2.cpp
)

add_executable(shadps5_videodec2_test ${VIDEODEC2_TEST_SOURCES})
target_link_libraries(shadps5_videodec2_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

set(VIDEOOUT_TEST_SOURCES
    # Under test: libSceVideoOut, with the event queues and what they need
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_videoout.cpp
)

add_executable(shadps5_videoout_test ${VIDEOOUT_TEST_SOURCES})
target_link_libraries(shadps5_videoout_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)

set(PRESENTER_TEST_SOURCES
    # Under test, with what it needs
    ${PRESENT_SOURCES}
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_presenter.cpp
)

add_executable(shadps5_presenter_test ${PRESENTER_TEST_SOURCES})
target_link_libraries(shadps5_presenter_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers
    SDL3::SDL3 Vulkan::Headers Dear_ImGui shadps5_test_recompiler sirit
    GPUOpen::VulkanMemoryAllocator)
shadps5_imgui(shadps5_presenter_test)
shadps5_host_shaders(shadps5_presenter_test)

# The shader recompiler and the rasterizer, on the presenter's device.
set(SHADER_TEST_SOURCES
    # Under test, with what it needs
    ${PRESENT_SOURCES}
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Tests
    test_shader_decode.cpp
    test_shader_translate.cpp
    test_rasterizer.cpp
    test_gpu_layouts.cpp
    test_tiling.cpp
)

add_executable(shadps5_shader_test ${SHADER_TEST_SOURCES})
target_link_libraries(shadps5_shader_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers
    SDL3::SDL3 Vulkan::Headers Dear_ImGui shadps5_test_recompiler sirit
    GPUOpen::VulkanMemoryAllocator)
shadps5_imgui(shadps5_shader_test)
shadps5_host_shaders(shadps5_shader_test)

foreach(target IN LISTS TEST_TARGETS)
    target_include_directories(${target} PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    # The pad's controller lights and closes SDL's gamepads.
    target_link_libraries(${target} PRIVATE SDL3::SDL3)
    target_link_libraries(${target} PRIVATE nlohmann_json::nlohmann_json tsl::robin_map
                          ZArchive::zarchive libdeflate::libdeflate_static xbyak::xbyak
                          Zydis::Zydis Boost::headers xxHash::xxhash magic_enum::magic_enum
                          Vulkan::Headers GPUOpen::VulkanMemoryAllocator shadps5_rasterizer_stub)
    # The GPU includes the rasterizer's headers, which include the recompiler's.
    target_include_directories(${target} PRIVATE
        $<TARGET_PROPERTY:sirit,INTERFACE_INCLUDE_DIRECTORIES>)
    if (WIN32)
        target_link_libraries(${target} PRIVATE mincore)
    endif()
    target_compile_options(${target} PRIVATE ${SHADPS5_WARNINGS})
    # Every test program has core/kernel/address_space.cpp, as the file system maps files with
    # the memory manager. On macOS its zerofill sections only load with these link options.
    shadps5_guest_address_space(${target})
    # The presenter's tests count frames against the clock, which a software Vulkan device
    # under the other tests' load can't keep: they run alone.
    if (target STREQUAL shadps5_presenter_test)
        set(test_properties RUN_SERIAL TRUE)
    else()
        set(test_properties)
    endif()
    gtest_discover_tests(${target}
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        DISCOVERY_TIMEOUT 60
        PROPERTIES ${test_properties}
    )
endforeach()
