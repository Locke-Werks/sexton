# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.28)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(sexton_launcher LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_AUTOMOC ON)
    enable_testing()
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Gui Quick Test)
set(CMAKE_AUTOMOC ON)

add_library(sexton_launcher STATIC
    include/sexton/launcher.h
    src/ranking.cpp
    src/controller.cpp
    src/shell.cpp
    src/key_hook.cpp
)
target_include_directories(sexton_launcher PUBLIC include)
target_compile_features(sexton_launcher PUBLIC cxx_std_23)
target_compile_definitions(sexton_launcher PRIVATE UNICODE _UNICODE NOMINMAX)
target_link_libraries(sexton_launcher PUBLIC Qt6::Core PRIVATE ole32 oleaut32 shell32 shlwapi user32 advapi32 uuid)

# The QML component, served at qrc:/sexton/launcher/Launcher.qml. Linked as an
# object library so the resource is not dropped from the static archive.
qt_add_resources(sexton_launcher "sexton_launcher_qml"
    PREFIX "/sexton/launcher"
    BASE qml
    FILES qml/Launcher.qml
)

add_executable(sexton-launcher-demo WIN32 demo/main.cpp)
target_compile_definitions(sexton-launcher-demo PRIVATE UNICODE _UNICODE NOMINMAX)
# The repo-wide crt_quiet.h keeps CRT asserts and crashes off the desktop.
set(SEXTON_TEST_INCLUDE ${CMAKE_CURRENT_SOURCE_DIR}/../../tests)
target_include_directories(sexton-launcher-demo PRIVATE ${SEXTON_TEST_INCLUDE})
target_link_libraries(sexton-launcher-demo PRIVATE sexton_launcher Qt6::Gui Qt6::Quick user32)
# launcher_typing_stress launches the demo itself, outside ctest's PATH.
if(COMMAND sexton_deploy_qt)
    sexton_deploy_qt(sexton-launcher-demo)
endif()

# Standalone lane builds lack the house test helpers; pull them in.
if(NOT COMMAND sexton_add_test)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/SextonTesting.cmake")
endif()
if(BUILD_TESTING OR PROJECT_IS_TOP_LEVEL)
    add_executable(tst_launcher tests/tst_launcher.cpp)
    target_include_directories(tst_launcher PRIVATE ${SEXTON_TEST_INCLUDE})
    target_link_libraries(tst_launcher PRIVATE sexton_launcher Qt6::Test)
    sexton_add_test(NAME launcher_unit COMMAND tst_launcher)

    # Drives the real keyboard. Labelled so a plain ctest run can exclude it:
    # ctest -LE interactive
    add_executable(launcher_typing_stress tests/typing_stress.cpp)
    target_compile_definitions(launcher_typing_stress PRIVATE UNICODE _UNICODE NOMINMAX)
    target_include_directories(launcher_typing_stress PRIVATE ${SEXTON_TEST_INCLUDE})
    target_link_libraries(launcher_typing_stress PRIVATE user32 winmm)
    sexton_add_test(NAME launcher_typing_stress COMMAND launcher_typing_stress $<TARGET_FILE:sexton-launcher-demo> 100)
    set_tests_properties(launcher_typing_stress PROPERTIES LABELS interactive TIMEOUT 600)
endif()
