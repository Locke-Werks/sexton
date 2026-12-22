# SPDX-License-Identifier: GPL-3.0-or-later
# sexton_core: planned file operations, the queue, locks, .sexton-trash, and
# the QML module Sexton.Ops with their views.
cmake_minimum_required(VERSION 3.28)

if(NOT DEFINED PROJECT_NAME)
    # Standalone: pull in the whole tree (for sexton_ui, the cmake helpers and
    # src/elevate), then build only what this directory defines.
    project(sexton_core_standalone LANGUAGES CXX)
    enable_testing()
    set(SEXTON_CORE_STANDALONE ON)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../.." sexton)
    if(TARGET sexton_core)
        return()  # the tree already added this directory
    endif()
    # sexton_ui's generated type registrations include its headers by bare
    # name (in flux in the ui lane at the time of writing).
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../ui/include/sexton/ui")
        target_include_directories(sexton_ui PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../ui/include/sexton/ui")
    endif()
endif()

find_package(Qt6 REQUIRED COMPONENTS Core Qml Quick)
set(CMAKE_AUTOMOC ON)

qt_add_qml_module(sexton_core
    URI Sexton.Ops
    VERSION 1.0
    OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qml/Sexton/Ops"
    STATIC
    SOURCES
        include/sexton/core.h
        include/sexton/ops.h
        src/win.h
        src/hash.h
        src/fs.cpp
        src/locks.cpp
        src/trash.cpp
        src/hash.cpp
        src/plan.cpp
        src/ops.cpp
    QML_FILES
        qml/PlanReview.qml
        qml/QueueView.qml
)

# BLAKE3's portable C, compiled as C++ so the tree needs no C language
# enabled. The SIMD paths are left out (assembly and intrinsics files would
# each need their own flags; portable already outruns a disk), so upstream's
# C-only dispatcher is replaced by src/blake3_dispatch_portable.cpp.
set(SEXTON_BLAKE3
    third_party/blake3/blake3.c
    third_party/blake3/blake3_portable.c
)
target_sources(sexton_core PRIVATE ${SEXTON_BLAKE3} src/blake3_dispatch_portable.cpp)
set_source_files_properties(${SEXTON_BLAKE3} PROPERTIES LANGUAGE CXX COMPILE_OPTIONS "/TP;/W0" SKIP_AUTOMOC ON)
target_include_directories(sexton_core PUBLIC include PRIVATE include/sexton third_party/blake3 src)
target_compile_definitions(sexton_core PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
    BLAKE3_NO_SSE2 BLAKE3_NO_SSE41 BLAKE3_NO_AVX2 BLAKE3_NO_AVX512 BLAKE3_USE_NEON=0)
target_link_libraries(sexton_core
    PUBLIC Qt6::Core Qt6::Qml Qt6::Quick sexton_ui
    PRIVATE ole32 shell32 advapi32 rstrtmgr cldapi bcrypt)
sexton_apply_qml_module(sexton_core)

if(SEXTON_BUILD_TESTS OR SEXTON_CORE_STANDALONE)
    add_executable(sexton_lockholder tests/lockholder.cpp)
    target_include_directories(sexton_lockholder PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../tests")
    target_compile_definitions(sexton_lockholder PRIVATE UNICODE _UNICODE NOMINMAX)

    add_executable(tst_core tests/tst_core.cpp)
    target_include_directories(tst_core PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../tests")
    target_compile_definitions(tst_core PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(tst_core PRIVATE sexton_core cldapi ole32)
    add_dependencies(tst_core sexton_lockholder)
    if(TARGET sexton-elevate)
        add_dependencies(tst_core sexton-elevate)
    endif()
    sexton_add_test(NAME core_plan
        COMMAND tst_core $<TARGET_FILE:sexton_lockholder> $<TARGET_FILE:sexton-elevate>)
    set_tests_properties(core_plan PROPERTIES SKIP_RETURN_CODE 77)

    add_executable(tst_queue_failed tests/tst_queue_failed.cpp)
    target_include_directories(tst_queue_failed PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../tests")
    target_compile_definitions(tst_queue_failed PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(tst_queue_failed PRIVATE sexton_core)
    sexton_add_test(NAME core_queue_failed COMMAND tst_queue_failed TIMEOUT 60)

    add_executable(tst_queue_rows tests/tst_queue_rows.cpp)
    target_include_directories(tst_queue_rows PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../tests")
    target_compile_definitions(tst_queue_rows PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(tst_queue_rows PRIVATE sexton_core)
    sexton_add_test(NAME core_queue_rows COMMAND tst_queue_rows TIMEOUT 60)
endif()
