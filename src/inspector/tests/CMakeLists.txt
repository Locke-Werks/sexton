# SPDX-License-Identifier: GPL-3.0-or-later
find_package(Qt6 REQUIRED COMPONENTS Test Sql)

# Inspector.qml imports Sexton.Ui. A plain copy of the ui lane's QML with a
# generated qmldir lets the load test run without building that lane.
set(UI_SRC "${CMAKE_CURRENT_SOURCE_DIR}/../../ui")
set(UI_STUB "${CMAKE_CURRENT_BINARY_DIR}/uiqml/Sexton/Ui")
file(GLOB UI_QML "${UI_SRC}/*.qml")
file(MAKE_DIRECTORY "${UI_STUB}")
set(QMLDIR "module Sexton.Ui\n")
foreach(f IN LISTS UI_QML)
    get_filename_component(n "${f}" NAME_WE)
    configure_file("${f}" "${UI_STUB}/${n}.qml" COPYONLY)
    if(n STREQUAL "Theme" OR n STREQUAL "Metrics" OR n STREQUAL "Format")
        string(APPEND QMLDIR "singleton ${n} 1.0 ${n}.qml\n")
    else()
        string(APPEND QMLDIR "${n} 1.0 ${n}.qml\n")
    endif()
endforeach()
file(WRITE "${UI_STUB}/qmldir" "${QMLDIR}")

# Standalone lane builds lack the house test helpers; pull them in.
if(NOT COMMAND sexton_add_test)
    include("${CMAKE_CURRENT_LIST_DIR}/../../../cmake/SextonTesting.cmake")
endif()
qt_add_executable(test_inspector test_inspector.cpp fixtures.h)
target_link_libraries(test_inspector PRIVATE sexton_inspector Qt6::Test Qt6::Sql)
target_compile_definitions(test_inspector PRIVATE
    INSPECTOR_QML="${CMAKE_CURRENT_SOURCE_DIR}/../qml/Inspector.qml"
    UI_IMPORT_PATH="${CMAKE_CURRENT_BINARY_DIR}/uiqml"
    NOMINMAX UNICODE _UNICODE)
sexton_add_test(NAME inspector_unit COMMAND test_inspector ENVIRONMENT "QT_QPA_PLATFORM=set:offscreen" TIMEOUT 600)

qt_add_executable(inspector_netcheck netcheck.cpp)
# Run by hand against S:, outside ctest, so it needs Qt beside it.
sexton_deploy_qt(inspector_netcheck)
target_link_libraries(inspector_netcheck PRIVATE sexton_inspector)
target_compile_definitions(inspector_netcheck PRIVATE NOMINMAX UNICODE _UNICODE)
set_target_properties(inspector_netcheck PROPERTIES WIN32_EXECUTABLE OFF)
sexton_add_test(NAME inspector_netcheck COMMAND inspector_netcheck ENVIRONMENT "QT_QPA_PLATFORM=set:offscreen" TIMEOUT 900)
# 77 = S: not reachable from this session.
set_tests_properties(inspector_netcheck PROPERTIES LABELS "network;live" SKIP_RETURN_CODE 77)
