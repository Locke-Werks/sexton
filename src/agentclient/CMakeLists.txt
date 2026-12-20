# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.28)
project(sexton_agentclient LANGUAGES CXX)

if(PROJECT_IS_TOP_LEVEL)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    enable_testing()
endif()

find_package(Qt6 REQUIRED COMPONENTS Core)

add_library(sexton_agentclient STATIC
    agentclient.cpp
    include/sexton/agentclient.h
)
set_target_properties(sexton_agentclient PROPERTIES AUTOMOC ON)
target_compile_features(sexton_agentclient PUBLIC cxx_std_23)
target_include_directories(sexton_agentclient PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(sexton_agentclient PUBLIC Qt6::Core)

# Live tests need a reachable agent server, the sexton key and an ssh host alias for it.
# They are labelled so a plain `ctest` in CI can exclude them (-LE live).
# Standalone lane builds lack the house test helpers; pull them in.
if(NOT COMMAND sexton_add_test)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/SextonTesting.cmake")
endif()
if(PROJECT_IS_TOP_LEVEL OR SEXTON_AGENTCLIENT_TESTS)
    foreach(t latency_test ops_test)
        add_executable(agentclient_${t} tests/${t}.cpp)
        target_link_libraries(agentclient_${t} PRIVATE sexton_agentclient)
        sexton_add_test(NAME agentclient_${t} COMMAND agentclient_${t})
        set_tests_properties(agentclient_${t} PROPERTIES LABELS live TIMEOUT 300)
    endforeach()
endif()
