# The files backend and window. Every suite works in a temporary directory it
# creates and removes; nothing else on the machine is changed.

function(sexton_files_test suite source)
    set(target tst_files_${suite})
    qt_add_executable(${target} ${source})
    target_link_libraries(${target} PRIVATE sexton_files Qt6::Core Qt6::Gui Qt6::Test)
    target_compile_options(${target} PRIVATE "/FI${PROJECT_SOURCE_DIR}/tests/crt_quiet.h")
    sexton_apply_warnings(${target})
    sexton_add_test(NAME files.${suite} COMMAND ${target} ENVIRONMENT "SEXTON_SEARCH_NO_SERVICE=set:1")
endfunction()

sexton_files_test(address tst_address.cpp)
sexton_files_test(model tst_folder_model.cpp)
sexton_files_test(ops tst_file_operations.cpp)
sexton_files_test(search tst_search.cpp)
sexton_files_test(preview tst_preview.cpp)
sexton_files_test(views tst_folder_views.cpp)
sexton_files_test(dnd tst_drag_drop.cpp)
sexton_files_test(routing tst_folder_routing.cpp)

# The helper round trip runs a copy of this test named sexton.exe beside a
# copy of the real helper, since the helper admits only that client.
sexton_files_test(shellhost tst_shellhost.cpp)
target_compile_definitions(tst_files_shellhost PRIVATE
    SEXTON_SHELLHOST_PATH="$<TARGET_FILE:sexton-shellhost>"
)
add_dependencies(tst_files_shellhost sexton-shellhost)

# The window itself, loaded offscreen with the modules sexton.exe links.
qt_add_executable(tst_files_ui tst_ui.cpp)
target_link_libraries(tst_files_ui PRIVATE sexton_host Qt6::Quick Qt6::Test)
target_compile_options(tst_files_ui PRIVATE "/FI${PROJECT_SOURCE_DIR}/tests/crt_quiet.h")
sexton_apply_warnings(tst_files_ui)
file(TO_CMAKE_PATH "$ENV{WINDIR}/Fonts" _sexton_fonts)
sexton_add_test(NAME files.ui COMMAND tst_files_ui -platform offscreen
    ENVIRONMENT "QT_QPA_FONTDIR=set:${_sexton_fonts}")
