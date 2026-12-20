# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.28)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(sexton_archive LANGUAGES C CXX)
    enable_testing()
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
endif()

set(SEXTON_NANAZIP_DIR ${CMAKE_CURRENT_LIST_DIR}/../../third_party/nanazip)
if(NOT TARGET sexton_7z)
    add_subdirectory(${SEXTON_NANAZIP_DIR} ${CMAKE_CURRENT_BINARY_DIR}/nanazip)
endif()

add_library(sexton_archive STATIC
    include/sexton/archive.h
    src/engine7z.h
    src/engine7z.cpp
    src/archive.cpp)
target_include_directories(sexton_archive PUBLIC ${CMAKE_CURRENT_LIST_DIR}/include)
# Only the COM interface headers are used; no 7-Zip code is linked statically.
target_include_directories(sexton_archive PRIVATE ${SEXTON_NANAZIP_DIR}/core/SevenZip/CPP)
target_compile_features(sexton_archive PUBLIC cxx_std_23)
target_compile_definitions(sexton_archive PRIVATE UNICODE _UNICODE NOMINMAX)
if(MSVC)
    target_compile_options(sexton_archive PRIVATE /W4 /utf-8 /permissive- /wd4100)
endif()
target_link_libraries(sexton_archive PUBLIC shell32 ole32 oleaut32 uuid)
# Consumers need the engine DLL beside their exe; the dependency makes it build.
add_dependencies(sexton_archive sexton_7z)

# Standalone lane builds lack the house test helpers; pull them in.
if(NOT COMMAND sexton_add_test)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/SextonTesting.cmake")
endif()
if(BUILD_TESTING OR PROJECT_IS_TOP_LEVEL)
    add_executable(sexton_archive_tests tests/archive_tests.cpp)
    target_link_libraries(sexton_archive_tests PRIVATE sexton_archive)
    target_compile_definitions(sexton_archive_tests PRIVATE UNICODE _UNICODE NOMINMAX)
    if(MSVC)
        target_compile_options(sexton_archive_tests PRIVATE /utf-8)
    endif()
    add_custom_command(TARGET sexton_archive_tests POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:sexton_7z> $<TARGET_FILE_DIR:sexton_archive_tests>)
    sexton_add_test(NAME sexton_archive_tests COMMAND sexton_archive_tests)
endif()
