# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.28)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(sexton_index LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    if(NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE Release)
    endif()
    enable_testing()
endif()

set(_sx_defs UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
set(_sx_opts $<$<CXX_COMPILER_ID:MSVC>:/W4 /permissive- /utf-8 /EHsc>)

# RE2 for regex search: linear time in the subject, so a pattern typed by
# anyone cannot stall the service (see PROVENANCE.md).
set(RE2_BUILD_TESTING OFF CACHE BOOL "" FORCE)
if(NOT TARGET re2)
    add_subdirectory(third_party/re2 EXCLUDE_FROM_ALL)
endif()

add_library(sexton_index STATIC
    src/semantic.cpp
    src/store.cpp
    src/ntfs.cpp
    src/snapshot.cpp
    src/query.cpp
    src/index.cpp
    src/handler.cpp
)
target_include_directories(sexton_index PUBLIC include PRIVATE src)
target_compile_features(sexton_index PUBLIC cxx_std_23)
target_compile_definitions(sexton_index PRIVATE ${_sx_defs})
target_compile_options(sexton_index PRIVATE ${_sx_opts})
target_link_libraries(sexton_index PUBLIC advapi32 PRIVATE re2::re2)

add_library(sexton_index_client STATIC src/client.cpp)
target_include_directories(sexton_index_client PUBLIC include PRIVATE src)
target_compile_features(sexton_index_client PUBLIC cxx_std_23)
target_compile_definitions(sexton_index_client PRIVATE ${_sx_defs})
target_compile_options(sexton_index_client PRIVATE ${_sx_opts})

# The history lane's Store + Tracer run inside the service; core.cmake keeps Qt out.
include(${CMAKE_CURRENT_SOURCE_DIR}/../history/core.cmake)

add_executable(sexton-indexd service/main.cpp)
target_compile_definitions(sexton-indexd PRIVATE ${_sx_defs})
target_compile_options(sexton-indexd PRIVATE ${_sx_opts})
target_link_libraries(sexton-indexd PRIVATE sexton_index sexton_index_client sexton_history_core wtsapi32 advapi32)
# The meaning model ships beside the service; the installer payload takes it from here.
set(SEXTON_INDEX_MODEL "${CMAKE_CURRENT_SOURCE_DIR}/model/sexton-names.sxm" CACHE INTERNAL "")
add_custom_command(TARGET sexton-indexd POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${SEXTON_INDEX_MODEL}" "$<TARGET_FILE_DIR:sexton-indexd>/sexton-names.sxm")

add_executable(sexton_index_tests tests/unit_tests.cpp)
target_include_directories(sexton_index_tests PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/../../tests)
target_compile_definitions(sexton_index_tests PRIVATE ${_sx_defs})
target_compile_options(sexton_index_tests PRIVATE ${_sx_opts})
target_link_libraries(sexton_index_tests PRIVATE sexton_index sexton_index_client)
target_compile_definitions(sexton_index_tests PRIVATE "SEXTON_TEST_MODEL=L\"${SEXTON_INDEX_MODEL}\"")
# Standalone lane builds lack the house test helpers; pull them in.
if(NOT COMMAND sexton_add_test)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/SextonTesting.cmake")
endif()
sexton_add_test(NAME sexton_index_tests COMMAND sexton_index_tests)

# Talks to the installed service as an unelevated caller; skips when it isn't installed.
add_executable(sexton_index_unelevated_test tests/unelevated_client_test.cpp)
target_compile_options(sexton_index_unelevated_test PRIVATE ${_sx_opts})
target_link_libraries(sexton_index_unelevated_test PRIVATE sexton_index_client advapi32)
sexton_add_test(NAME sexton_index_unelevated_test COMMAND sexton_index_unelevated_test)

# Phase check. Needs an elevated shell (raw volume reads); not part of the default ctest run.
add_executable(sexton_index_bench tests/bench.cpp)
target_include_directories(sexton_index_bench PRIVATE src ${CMAKE_CURRENT_SOURCE_DIR}/../../tests)
target_compile_definitions(sexton_index_bench PRIVATE ${_sx_defs})
target_compile_options(sexton_index_bench PRIVATE ${_sx_opts})
target_link_libraries(sexton_index_bench PRIVATE sexton_index psapi)
target_compile_definitions(sexton_index_bench PRIVATE "SEXTON_BENCH_MODEL=L\"${SEXTON_INDEX_MODEL}\"")
option(SEXTON_INDEX_PHASE_CHECK "register the admin-only index bench with ctest" OFF)
if(SEXTON_INDEX_PHASE_CHECK)
    sexton_add_test(NAME sexton_index_bench COMMAND sexton_index_bench C F)
    set_tests_properties(sexton_index_bench PROPERTIES LABELS phase)
endif()
