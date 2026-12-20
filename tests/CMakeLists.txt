# Sexton test suites. Each works in a temporary directory it creates and
# removes; nothing else on the machine is changed.
add_subdirectory(files)

# Against the installed index service; labelled live so plain runs skip it.
add_executable(index_e2e index_e2e.cpp)
target_compile_definitions(index_e2e PRIVATE UNICODE _UNICODE NOMINMAX)
target_include_directories(index_e2e PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(index_e2e PRIVATE sexton_index_client)
sexton_add_test(NAME index_e2e COMMAND index_e2e)
set_tests_properties(index_e2e PROPERTIES LABELS live SKIP_RETURN_CODE 77)
