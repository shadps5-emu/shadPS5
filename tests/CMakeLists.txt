# SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
# SPDX-License-Identifier: GPL-2.0-or-later

include(GoogleTest)

set(TEST_TARGETS
    shadps5_log_test
    shadps5_path_util_test
    shadps5_cli_test
    shadps5_emulator_settings_test
    shadps5_param_test
    shadps5_file_sys_test
    shadps5_address_space_test
    shadps5_elf_test
    shadps5_memory_test
    shadps5_module_test
    shadps5_linker_test
    shadps5_pthread_test
    shadps5_signals_test
    shadps5_tls_test
    shadps5_agc_test
    shadps5_equeue_test
    shadps5_ampr_test
    shadps5_time_test
    shadps5_videoout_test
    shadps5_presenter_test
    shadps5_userservice_test
    shadps5_libc_internal_test
    shadps5_pad_test
    shadps5_shader_test
    shadps5_system_test
)

# Every test program needs the log, which names threads and reads the emulator settings.
# path_util finds games through the file system, which needs the file helpers.
# The game backends read .pkg files, whose install metadata is zipped.
link_libraries(libdeflate::libdeflate_static)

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
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/directories/base_directory.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/directories/normal_directory.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/directories/pfs_directory.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/fs.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/ifile.cpp

    # The game backends read .pkg files too
    ${CMAKE_SOURCE_DIR}/src/common/crypto.cpp
    ${CMAKE_SOURCE_DIR}/src/common/kraken.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/npbind.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/param.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/ps5_pkg.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/ps5_pkg_extract.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/ps5_pkg_image.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/ps5_pkg_keys.cpp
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

# The guest's address space, and what it needs.
set(ADDRESS_SPACE_SOURCES
    ${CMAKE_SOURCE_DIR}/src/common/spin_lock.cpp
    ${CMAKE_SOURCE_DIR}/src/core/address_space.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_format/param.cpp
)

# Loading and running the game's code: the modules, the linker, the HLE libraries, the CPU patches
# and the signal handlers, which need each other.
set(GAME_CODE_SOURCES
    ${CMAKE_SOURCE_DIR}/src/common/decoder.cpp
    ${CMAKE_SOURCE_DIR}/src/common/signal_context.cpp
    ${CMAKE_SOURCE_DIR}/src/core/aerolib/aerolib.cpp
    ${CMAKE_SOURCE_DIR}/src/core/aerolib/stubs.cpp
    ${CMAKE_SOURCE_DIR}/src/core/cpu_patches.cpp
    ${CMAKE_SOURCE_DIR}/src/core/debug_state.cpp
    ${CMAKE_SOURCE_DIR}/src/core/exception_log.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/agc/agc.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/agc/shader_dump.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/ampr/ampr.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/amdgpu/shader_map.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/equeue.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/devices/random_device.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/devices/srandom_device.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/devices/urandom_device.cpp
    ${CMAKE_SOURCE_DIR}/src/core/file_sys/devices/zero_device.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/file_system.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/kernel.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/memory.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/process.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/time.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/sync/mutex.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/condvar.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/mutex.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/pthread.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/pthread_attr.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/pthread_spec.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/semaphore.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/event_flag.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/sleepq.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/stack.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/stack_asm.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/tcb.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/kernel/threads/thread_state.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/libc_internal/libc_internal.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/libs.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/pad/pad.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/rtc/rtc.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/save_data/savedata.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/save_data/savedatadialog.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/system/commondialog.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/system/msgdialog.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/system/msgdialog_ui.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/system/systemservice.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/system/userservice.cpp
    ${CMAKE_SOURCE_DIR}/src/core/libraries/videoout/video_out.cpp
    ${CMAKE_SOURCE_DIR}/src/core/linker.cpp
    ${CMAKE_SOURCE_DIR}/src/core/loader/dwarf.cpp
    ${CMAKE_SOURCE_DIR}/src/core/loader/elf.cpp
    ${CMAKE_SOURCE_DIR}/src/core/loader/symbols_resolver.cpp
    ${CMAKE_SOURCE_DIR}/src/core/memory.cpp
    ${CMAKE_SOURCE_DIR}/src/core/module.cpp
    ${CMAKE_SOURCE_DIR}/src/core/signals.cpp
    ${CMAKE_SOURCE_DIR}/src/core/thread.cpp
    ${CMAKE_SOURCE_DIR}/src/core/tls.cpp
    ${CMAKE_SOURCE_DIR}/src/core/user_manager.cpp
    ${CMAKE_SOURCE_DIR}/src/core/user_settings.cpp
    ${CMAKE_SOURCE_DIR}/src/input/controller.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/amdgpu/oberon.cpp
)

# The shader recompiler's decoder, for the shader list's instructions.
set(SHADER_DECODER_SOURCES
    ${CMAKE_SOURCE_DIR}/src/shader_recompiler/frontend/decode.cpp
    ${CMAKE_SOURCE_DIR}/src/shader_recompiler/frontend/format.cpp
    ${CMAKE_SOURCE_DIR}/src/shader_recompiler/frontend/instruction.cpp
    ${CMAKE_SOURCE_DIR}/src/shader_recompiler/frontend/instruction_text.cpp
    ${CMAKE_SOURCE_DIR}/src/shader_recompiler/frontend/opcodes_ps5.cpp
)

# The devtools' windows over the game's code and memory, and the module and shader lists. Link
# Dear_ImGui.
set(DEVTOOLS_SOURCES
    ${SHADER_DECODER_SOURCES}
    ${CMAKE_SOURCE_DIR}/src/core/devtools/guest_code.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/disassembler.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/memory_map.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/memory_search.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/memory_viewer.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/module_list.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/shader_list.cpp
)

# ImGui's fonts, built once for the tests that draw it.
add_library(shadps5_imgui_fonts STATIC ${CMAKE_SOURCE_DIR}/src/imgui/renderer/font_data.cpp)
add_dependencies(shadps5_imgui_fonts ImGui_Resources)
target_include_directories(shadps5_imgui_fonts PRIVATE ${IMGUI_RESOURCES_INCLUDE})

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

# The rasterizer, which compiles a draw's shaders on the presenter's device, with its caches,
# scheduler and host passes, as in shadPS4. Link shadps5_test_recompiler, sirit and VMA.
set(RASTERIZER_SOURCES
    ${CMAKE_SOURCE_DIR}/src/common/number_utils.cpp
    ${CMAKE_SOURCE_DIR}/src/common/recursive_lock.cpp
    ${CMAKE_SOURCE_DIR}/src/common/slot_vector.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/amdgpu/tiling_ps5.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/buffer_cache/buffer.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/buffer_cache/buffer_cache.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/page_manager.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/host_passes/pp_pass.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/oberon_to_vk.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_graphics_pipeline.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_pipeline_cache.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_pipeline_common.cpp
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
# shadPS4's renderer, the files that call its rasterizer and the shader and rasterizer tests
# include the recompiler's headers, so they're built as it is.
list(TRANSFORM SHADPS4_RENDERER_SOURCES PREPEND ${CMAKE_SOURCE_DIR}/
     OUTPUT_VARIABLE TEST_SHADPS4_RENDERER_SOURCES)
set_source_files_properties(
    ${TEST_SHADPS4_RENDERER_SOURCES}
    ${CMAKE_CURRENT_SOURCE_DIR}/test_shader_translate.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/test_rasterizer.cpp
    PROPERTIES COMPILE_OPTIONS "${SHADPS4_CODE_WARNINGS}")

# The window and the presenter, with ImGui, the devtools and the rasterizer. Link Dear_ImGui,
# shadps5_imgui_fonts, shadps5_test_recompiler and sirit.
set(PRESENT_SOURCES
    ${RASTERIZER_SOURCES}
    ${CMAKE_SOURCE_DIR}/src/core/devtools/layer.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/layer_extra.cpp
    ${CMAKE_SOURCE_DIR}/src/core/devtools/widget/frame_graph.cpp
    ${DEVTOOLS_SOURCES}
    ${CMAKE_SOURCE_DIR}/src/imgui/renderer/font_stack.cpp
    ${CMAKE_SOURCE_DIR}/src/imgui/renderer/imgui_core.cpp
    ${CMAKE_SOURCE_DIR}/src/imgui/renderer/imgui_impl_sdl3.cpp
    ${CMAKE_SOURCE_DIR}/src/imgui/renderer/imgui_impl_vulkan.cpp
    ${CMAKE_SOURCE_DIR}/src/input/default_bindings.cpp
    ${CMAKE_SOURCE_DIR}/src/sdl_window.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_common.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_instance.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_platform.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_presenter.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_shader_util.cpp
    ${CMAKE_SOURCE_DIR}/src/video_core/renderer_vulkan/vk_swapchain.cpp
)

# The presenter's targets build the host shaders first.
function(shadps5_host_shaders target)
    add_dependencies(${target} host_shaders)
    target_include_directories(${target} PRIVATE ${HOST_SHADERS_INCLUDE})
endfunction()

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
    SDL3::SDL3 Vulkan::Headers Dear_ImGui shadps5_imgui_fonts
    shadps5_test_recompiler sirit
    GPUOpen::VulkanMemoryAllocator)

shadps5_guest_address_space(shadps5_file_sys_test)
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
shadps5_guest_address_space(shadps5_address_space_test)



set(ELF_TEST_SOURCES
    # Under test
    ${CMAKE_SOURCE_DIR}/src/core/loader/dwarf.cpp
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
    ${CMAKE_SOURCE_DIR}/src/core/memory.cpp
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp

    # Tests
    test_memory.cpp
)

add_executable(shadps5_memory_test ${MEMORY_TEST_SOURCES})
target_link_libraries(shadps5_memory_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_memory_test)


set(MODULE_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # Tests
    test_module.cpp
)

add_executable(shadps5_module_test ${MODULE_TEST_SOURCES})
target_link_libraries(shadps5_module_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_module_test)


set(LINKER_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # The devtools, drawn by their tests
    ${DEVTOOLS_SOURCES}

    # Tests
    test_linker.cpp
    test_guest_code.cpp
)

add_executable(shadps5_linker_test ${LINKER_TEST_SOURCES})
target_link_libraries(shadps5_linker_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers Dear_ImGui)
shadps5_guest_address_space(shadps5_linker_test)

add_executable(shadps5_pthread_test
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp
    test_pthread.cpp
)
target_link_libraries(shadps5_pthread_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_pthread_test)

set(SIGNALS_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # Tests
    test_signals.cpp
)

add_executable(shadps5_signals_test ${SIGNALS_TEST_SOURCES})
target_link_libraries(shadps5_signals_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_signals_test)

set(TLS_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # Tests
    test_tls.cpp
)

add_executable(shadps5_tls_test ${TLS_TEST_SOURCES})
target_link_libraries(shadps5_tls_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_tls_test)

set(AGC_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # Tests
    test_agc.cpp
    test_oberon.cpp
)

add_executable(shadps5_agc_test ${AGC_TEST_SOURCES})
target_link_libraries(shadps5_agc_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_agc_test)

set(EQUEUE_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # Tests
    test_equeue.cpp
)

add_executable(shadps5_equeue_test ${EQUEUE_TEST_SOURCES})
target_link_libraries(shadps5_equeue_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_equeue_test)

set(AMPR_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # Tests
    test_ampr.cpp
)

add_executable(shadps5_ampr_test ${AMPR_TEST_SOURCES})
target_link_libraries(shadps5_ampr_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_ampr_test)

set(TIME_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # Tests
    test_time.cpp
)

add_executable(shadps5_time_test ${TIME_TEST_SOURCES})
target_link_libraries(shadps5_time_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_time_test)

set(VIDEOOUT_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # Tests
    test_videoout.cpp
)

add_executable(shadps5_videoout_test ${VIDEOOUT_TEST_SOURCES})
target_link_libraries(shadps5_videoout_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_videoout_test)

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
    SDL3::SDL3 Vulkan::Headers Dear_ImGui shadps5_imgui_fonts
    shadps5_test_recompiler sirit
    GPUOpen::VulkanMemoryAllocator)

shadps5_guest_address_space(shadps5_presenter_test)
shadps5_host_shaders(shadps5_presenter_test)

set(USERSERVICE_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # Tests
    test_userservice.cpp
)

add_executable(shadps5_userservice_test ${USERSERVICE_TEST_SOURCES})
target_link_libraries(shadps5_userservice_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_userservice_test)

set(LIBC_INTERNAL_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # Tests
    test_libc_internal.cpp
)

add_executable(shadps5_libc_internal_test ${LIBC_INTERNAL_TEST_SOURCES})
target_link_libraries(shadps5_libc_internal_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_libc_internal_test)

set(PAD_TEST_SOURCES
    # Under test, with what it needs: the pad library (in GAME_CODE_SOURCES) and the window's
    # bindings
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}
    ${CMAKE_SOURCE_DIR}/src/input/default_bindings.cpp

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # Tests
    test_pad.cpp
)

add_executable(shadps5_pad_test ${PAD_TEST_SOURCES})
target_link_libraries(shadps5_pad_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_pad_test)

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
    SDL3::SDL3 Vulkan::Headers Dear_ImGui shadps5_imgui_fonts shadps5_test_recompiler sirit
    GPUOpen::VulkanMemoryAllocator)

shadps5_guest_address_space(shadps5_shader_test)
shadps5_host_shaders(shadps5_shader_test)

set(SYSTEM_TEST_SOURCES
    # Under test, with what it needs
    ${GAME_CODE_SOURCES}
    ${ADDRESS_SPACE_SOURCES}
    ${SETTINGS_AND_LOG_SOURCES}

    # Stubs that replace dependencies
    ${CMAKE_SOURCE_DIR}/stubs/src/rasterizer.cpp
    ${CMAKE_SOURCE_DIR}/stubs/src/imgui_layer.cpp

    # Tests
    test_system.cpp
)

add_executable(shadps5_system_test ${SYSTEM_TEST_SOURCES})
target_link_libraries(shadps5_system_test PRIVATE GTest::gtest_main spdlog::spdlog fmt::fmt Boost::headers)
shadps5_guest_address_space(shadps5_system_test)

# The game code's dialogs draw with ImGui and name their states with magic_enum.
foreach(target shadps5_file_sys_test shadps5_module_test shadps5_linker_test shadps5_pthread_test
               shadps5_signals_test
               shadps5_tls_test shadps5_agc_test shadps5_equeue_test shadps5_ampr_test
               shadps5_time_test shadps5_videoout_test shadps5_presenter_test
               shadps5_userservice_test shadps5_libc_internal_test shadps5_pad_test
               shadps5_shader_test shadps5_system_test)
    target_link_libraries(${target} PRIVATE Dear_ImGui magic_enum::magic_enum)
endforeach()

foreach(target IN LISTS TEST_TARGETS)
    target_include_directories(${target} PRIVATE
        ${CMAKE_SOURCE_DIR}/src
    )
    # The pad's controller lights and closes SDL's gamepads.
    target_link_libraries(${target} PRIVATE SDL3::SDL3)
    target_link_libraries(${target} PRIVATE nlohmann_json::nlohmann_json tsl::robin_map
                          ZArchive::zarchive xbyak::xbyak Zydis::Zydis magic_enum::magic_enum
                          xxHash::xxhash Vulkan::Headers Boost::headers)
    if (WIN32)
        target_link_libraries(${target} PRIVATE mincore)
    endif()
    target_compile_options(${target} PRIVATE ${SHADPS5_WARNINGS})
    # The renderer's host shaders, built to SPIR-V headers
    add_dependencies(${target} host_shaders)
    target_include_directories(${target} PRIVATE ${HOST_SHADERS_INCLUDE})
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
