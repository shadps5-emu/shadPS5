# SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
# SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later
# History:
#   2026-12-08  Copied from shadPS4: the fonts, from src/imgui/renderer/fonts, are embedded as
#               compressed arrays.
#   2026-12-23  The trophies' pictures and sound, from src/resources, are embedded as they are.

project(ImGui_Resources)

add_executable(Dear_ImGui_FontEmbed ${CMAKE_SOURCE_DIR}/externals/imgui/misc/fonts/binary_to_compressed_c.cpp)

set(FONT_LIST
    NotoSansArabic-Regular.ttf
    NotoSansCJK-Regular.ttc
    NotoSans-Regular.ttf
    NotoSansSymbols2-Regular.ttf
    NotoSansThai-Regular.ttf
    ProggyVector-Regular.ttf
)

set(OutputList "")
FOREACH (FONT_FILE ${FONT_LIST})
    string(REGEX REPLACE "-" "_" fontname ${FONT_FILE})
    string(TOLOWER ${fontname} fontname)
    string(REGEX REPLACE "\\.(ttf|otf|ttc)$" "" fontname_cpp ${fontname})
    set(fontname_cpp "imgui_font_${fontname_cpp}")

    MESSAGE(STATUS "Embedding font ${FONT_FILE}")
    set(OUTPUT "generated_fonts/imgui_fonts/${fontname}")
    add_custom_command(
        OUTPUT "${OUTPUT}.g.cpp"
        COMMAND ${CMAKE_COMMAND} -E make_directory "generated_fonts/imgui_fonts"
        COMMAND $<TARGET_FILE:Dear_ImGui_FontEmbed> -nostatic "${CMAKE_CURRENT_SOURCE_DIR}/fonts/${FONT_FILE}" ${fontname_cpp} > "${OUTPUT}.g.cpp"
        DEPENDS Dear_ImGui_FontEmbed "fonts/${FONT_FILE}"
        USES_TERMINAL
    )
    list(APPEND OutputList "${OUTPUT}.g.cpp")
ENDFOREACH ()

foreach (RESOURCE bronze.png gold.png platinum.png silver.png trophy.wav)
    string(REPLACE "." "_" resource_cpp ${RESOURCE})
    set(OUTPUT "generated_fonts/resources/${RESOURCE}.g.cpp")
    add_custom_command(
        OUTPUT "${OUTPUT}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "generated_fonts/resources"
        COMMAND $<TARGET_FILE:Dear_ImGui_FontEmbed> -u8 -nocompress -nostatic "${CMAKE_SOURCE_DIR}/src/resources/${RESOURCE}" ${resource_cpp} > "${OUTPUT}"
        DEPENDS Dear_ImGui_FontEmbed "${CMAKE_SOURCE_DIR}/src/resources/${RESOURCE}"
    )
    list(APPEND OutputList "${OUTPUT}")
endforeach ()

add_library(ImGui_Resources STATIC ${OutputList})
set(IMGUI_RESOURCES_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/generated_fonts PARENT_SCOPE)
