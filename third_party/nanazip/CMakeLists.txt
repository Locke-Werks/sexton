# SPDX-License-Identifier: GPL-3.0-or-later
# Builds the NanaZip 7-Zip core (with NanaZip's Zstandard/LZ4 handlers) as
# sexton-7z.dll. It stays a separate DLL so its LGPL + unRAR terms stay with it.
cmake_minimum_required(VERSION 3.28)
if(PROJECT_IS_TOP_LEVEL OR NOT DEFINED PROJECT_NAME)
    project(sexton_7z LANGUAGES C CXX)
endif()

include(${CMAKE_CURRENT_LIST_DIR}/sources.cmake)
list(TRANSFORM SEXTON_7Z_SOURCES PREPEND ${CMAKE_CURRENT_LIST_DIR}/)

add_library(sexton_7z SHARED ${SEXTON_7Z_SOURCES}
    ${CMAKE_CURRENT_LIST_DIR}/core/SevenZip/CPP/7zip/Archive/Archive2.def)
set_target_properties(sexton_7z PROPERTIES
    OUTPUT_NAME sexton-7z
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    CXX_STANDARD 17)
target_include_directories(sexton_7z PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/shim
    ${CMAKE_CURRENT_LIST_DIR}/codecs
    ${CMAKE_CURRENT_LIST_DIR}/codecs/Zstandard
    ${CMAKE_CURRENT_LIST_DIR}/codecs/LZ4
    ${CMAKE_CURRENT_LIST_DIR}/codecs/xxHash)
target_compile_definitions(sexton_7z PRIVATE
    Z7_EXTERNAL_CODECS NSIS_SCRIPT ZSTD_MULTITHREAD ZSTD_LEGACY_SUPPORT
    ZSTD_DISABLE_ASM UNICODE _UNICODE
    _CRT_SECURE_NO_WARNINGS)
if(MSVC)
    # Upstream disables the same warnings; this is vendored code we do not edit.
    target_compile_options(sexton_7z PRIVATE /W3 /wd4100 /wd4113 /wd4127 /wd4146
        /wd4189 /wd4200 /wd4244 /wd4267 /wd4334 /wd4702 /wd4996 /utf-8 /MP)
endif()
target_link_libraries(sexton_7z PRIVATE oleaut32 ole32 user32 advapi32)

install(FILES
    ${CMAKE_CURRENT_LIST_DIR}/7-Zip-License.txt
    ${CMAKE_CURRENT_LIST_DIR}/NanaZip-License.md
    DESTINATION . OPTIONAL)
# Licence notices travel beside the DLL in the build tree too.
add_custom_command(TARGET sexton_7z POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_CURRENT_LIST_DIR}/7-Zip-License.txt
        ${CMAKE_CURRENT_LIST_DIR}/NanaZip-License.md
        $<TARGET_FILE_DIR:sexton_7z>)
