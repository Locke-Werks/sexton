cmake_minimum_required(VERSION 3.28)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(SextonVersion)

project(Sexton VERSION ${SEXTON_VERSION} LANGUAGES CXX)

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "Sexton builds for x64 only")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(SEXTON_HARDENING "Exploit mitigation compile and link flags" ON)
option(SEXTON_WERROR "Treat warnings as errors (CI)" OFF)
option(SEXTON_BUILD_TESTS "Build the test suites" ON)

include(SextonWarnings)
include(SextonHardening)
# Every object linked into a /GUARD:EHCONT image must carry the metadata, and
# the lane libraries are compiled outside sexton_apply_hardening.
if(MSVC AND SEXTON_HARDENING)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX,C>:/guard:ehcont> $<$<COMPILE_LANGUAGE:CXX,C>:/guard:cf>)
endif()
include(SextonManifest)
include(SextonResources)

find_package(Qt6 6.8 REQUIRED COMPONENTS Core Gui Qml Quick QuickControls2 Concurrent Test)
qt_standard_project_setup(REQUIRES 6.8)
qt_policy(SET QTP0004 NEW)
include(SextonTesting)

# One output directory, so sexton.exe, sexton-shellhost.exe and the tests sit
# beside each other and beside the deployed Qt runtime.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

if(SEXTON_BUILD_TESTS)
    enable_testing()
    set(BUILD_TESTING ON)
endif()

# The UI kit and the files app come first: other lanes' libraries link to
# them. Each optional lane joins the build only once its directory exists.
add_subdirectory(src/ui)
add_subdirectory(src/shellhost)
foreach(lane core archive index launcher inspector history elevate collections agentclient)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/${lane}/CMakeLists.txt")
        add_subdirectory(src/${lane})
    endif()
endforeach()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/agent/CMakeLists.txt")
    add_subdirectory(agent)
endif()
add_subdirectory(src/app)

if(SEXTON_BUILD_TESTS)
    add_subdirectory(tests)
endif()
