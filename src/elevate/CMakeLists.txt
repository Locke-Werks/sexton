# SPDX-License-Identifier: GPL-3.0-or-later
# sexton-elevate.exe: the one-shot elevated helper. requireAdministrator,
# one action per run, arguments validated, static CRT, no Qt.
cmake_minimum_required(VERSION 3.28)
if(NOT DEFINED PROJECT_NAME)
    project(sexton_elevate LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../../cmake")
    include(SextonManifest)
endif()

add_executable(sexton-elevate WIN32 main.cpp)
target_compile_definitions(sexton-elevate PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(sexton-elevate PRIVATE shell32 advapi32)
set_property(TARGET sexton-elevate PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
sexton_embed_manifest(sexton-elevate "${CMAKE_CURRENT_SOURCE_DIR}/elevate.manifest")
if(COMMAND sexton_apply_warnings)
    sexton_apply_warnings(sexton-elevate)
    sexton_apply_hardening(sexton-elevate)
endif()
if(COMMAND sexton_embed_resources)
    sexton_embed_resources(sexton-elevate "${PROJECT_SOURCE_DIR}/assets/sexton.ico" "Sexton elevated helper")
endif()
install(TARGETS sexton-elevate RUNTIME DESTINATION .)
