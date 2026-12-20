# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.28)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(sexton_history LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    find_package(Qt6 REQUIRED COMPONENTS Core Qml)
    enable_testing()
    set(SEXTON_HISTORY_TESTS ON)
endif()

set(CMAKE_AUTOMOC ON)

include(${CMAKE_CURRENT_SOURCE_DIR}/core.cmake)

# The QML model on top of the core. Only the app links this.
add_library(sexton_history STATIC
    include/sexton/history_model.h
    history_model.cpp
)
target_include_directories(sexton_history PUBLIC include)
target_compile_definitions(sexton_history PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(sexton_history PUBLIC sexton_history_core Qt6::Core Qt6::Qml)
qt_add_resources(sexton_history "sexton_history_qml"
    PREFIX "/qt/qml/Sexton/History"
    BASE qml
    FILES qml/History.qml
)

# The console tool needs no Qt: it uses only the core header.
add_executable(sexton-history console_main.cpp)
target_compile_definitions(sexton-history PRIVATE UNICODE _UNICODE NOMINMAX)
target_link_libraries(sexton-history PRIVATE sexton_history_core)

# Standalone lane builds lack the house test helpers; pull them in.
if(NOT COMMAND sexton_add_test)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/SextonTesting.cmake")
endif()
if(SEXTON_HISTORY_TESTS OR SEXTON_BUILD_TESTS)
    add_executable(history_test_helper tests/helper_writer.cpp)
    target_compile_definitions(history_test_helper PRIVATE UNICODE _UNICODE)
    add_executable(history_attribution_test tests/attribution_test.cpp)
    target_compile_definitions(history_attribution_test PRIVATE UNICODE _UNICODE NOMINMAX)
    target_link_libraries(history_attribution_test PRIVATE sexton_history_core)
    sexton_add_test(NAME history_attribution
             COMMAND history_attribution_test $<TARGET_FILE:history_test_helper>)
    set_tests_properties(history_attribution PROPERTIES SKIP_RETURN_CODE 77
        ENVIRONMENT "PATH=${QT6_INSTALL_PREFIX}/bin;$ENV{PATH}")
endif()
