# SPDX-License-Identifier: GPL-3.0-or-later
# sexton_inspector: file structure (vendored Strata core and parsers), NTFS
# facts, the buffered reader and thumbnails, plus the Sexton.Inspector QML
# module carrying Inspector.qml.
cmake_minimum_required(VERSION 3.28)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(sexton_inspector LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_AUTOMOC ON)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Qml Quick Test)
    qt_standard_project_setup(REQUIRES 6.8)
    enable_testing()
    set(SEXTON_INSPECTOR_STANDALONE ON)
else()
    find_package(Qt6 REQUIRED COMPONENTS Core Gui Qml Quick Test)
endif()

file(GLOB STRATA_SOURCES CONFIGURE_DEPENDS strata/src/*.cpp strata/parsers/*.cpp)

qt_add_library(sexton_inspector STATIC
    include/sexton/inspector.h
    src/bounded.h
    src/file_reader.cpp
    src/disk_facts.cpp
    src/inspect.cpp
    src/thumbnails.cpp
    src/qt_model.cpp
    ${STRATA_SOURCES})
set_target_properties(sexton_inspector PROPERTIES AUTOMOC ON)

qt_add_qml_module(sexton_inspector
    URI Sexton.Inspector
    VERSION 1.0
    OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qml/Sexton/Inspector"
    QML_FILES qml/Inspector.qml
    NO_PLUGIN_OPTIONAL)

target_include_directories(sexton_inspector
    PUBLIC include strata/include
    PRIVATE src strata/parsers)
target_compile_definitions(sexton_inspector PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE)
target_link_libraries(sexton_inspector PUBLIC Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick
    PRIVATE ole32 shell32 shlwapi advapi32)
if(MSVC)
    target_compile_options(sexton_inspector PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus /EHsc)
endif()
if(COMMAND sexton_apply_warnings)
    sexton_apply_warnings(sexton_inspector)
endif()

if(BUILD_TESTING OR SEXTON_INSPECTOR_STANDALONE)
    add_subdirectory(tests)
endif()
