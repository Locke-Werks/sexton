# SPDX-License-Identifier: GPL-3.0-or-later
# Sexton collections: shelf, duplicate finder, compare and sync, custom
# actions. Static library sexton_collections plus QML module Sexton.Collections.
cmake_minimum_required(VERSION 3.28)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    # Standalone: pull in the house cmake and the UI kit the views import.
    project(sexton_collections LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    # src/ui finds its fonts and windeployqt its qmldir through the repo root.
    get_filename_component(PROJECT_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/../../cmake")
    include(SextonWarnings)
    include(SextonHardening)
    find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2)
    qt_standard_project_setup(REQUIRES 6.8)
    qt_policy(SET QTP0004 NEW)
    include(SextonTesting)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    enable_testing()
    set(SEXTON_BUILD_TESTS ON)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../ui" "${CMAKE_BINARY_DIR}/ui")
endif()

qt_add_qml_module(sexton_collections
    URI Sexton.Collections
    VERSION 1.0
    OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qml/Sexton/Collections"
    STATIC
    SOURCES
        include/sexton/collections.h
        include/sexton/collections_models.h
        src/shelf.cpp
        src/duplicates.cpp
        src/compare.cpp
        src/actions.cpp
        src/models.cpp
    QML_FILES
        qml/ShelfView.qml
        qml/DuplicatesView.qml
        qml/CompareView.qml
        qml/ActionsView.qml
)
target_include_directories(sexton_collections
    PUBLIC include
    PRIVATE third_party/xxhash src include/sexton)
target_compile_definitions(sexton_collections PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(sexton_collections
    PUBLIC Qt6::Core Qt6::Qml Qt6::Quick sexton_ui
    PRIVATE advapi32 shell32 user32)
sexton_apply_qml_module(sexton_collections)

if(SEXTON_BUILD_TESTS)
    add_executable(collections_test tests/collections_test.cpp)
    target_compile_definitions(collections_test PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(collections_test PRIVATE sexton_collections shell32)
    sexton_apply_warnings(collections_test)
    sexton_add_test(NAME collections COMMAND collections_test)
endif()
