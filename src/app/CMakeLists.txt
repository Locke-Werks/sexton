# sexton.exe and the two QML modules it is built from:
#   Sexton.App    window host (Apps.open) and the worker pool
#   Sexton.Files  the file manager: namespace, folder model, operations, search

qt_add_qml_module(sexton_app
    URI Sexton.App
    VERSION 1.0
    OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qml/Sexton/App"
    STATIC
    SOURCES
        app_windows.h   app_windows.cpp
        worker.h        worker.cpp
)
target_include_directories(sexton_app PUBLIC "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(sexton_app
    PUBLIC Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick Qt6::Concurrent
    PRIVATE ole32
)
sexton_apply_qml_module(sexton_app)

# The QML lives in files/qml/ but is served from the module's root, where
# files of one module see each other without an import.
set(SEXTON_FILES_QML
    files/qml/FilesFormat.js
    files/qml/PlacesPane.qml
    files/qml/FileTable.qml
    files/qml/FilePicker.qml
    files/qml/AddressBar.qml
    files/qml/IconGrid.qml
    files/qml/ConflictDialog.qml
    files/qml/OperationStrip.qml
    files/qml/TabBar.qml
    files/qml/PreviewPane.qml
    files/qml/InspectorColumn.qml
    files/qml/SelectionProperties.qml
    files/qml/FolderTab.qml
    files/qml/Main.qml
)
foreach(f IN LISTS SEXTON_FILES_QML)
    get_filename_component(name "${f}" NAME)
    set_source_files_properties(${f} PROPERTIES QT_RESOURCE_ALIAS "${name}")
endforeach()

qt_add_qml_module(sexton_files
    URI Sexton.Files
    VERSION 1.0
    OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qml/Sexton/Files"
    STATIC
    QML_FILES
        ${SEXTON_FILES_QML}
    SOURCES
        files/address.h                   files/address.cpp
        files/com_util.h                  files/com_util.cpp
        files/dir_watcher.h               files/dir_watcher.cpp
        files/file_clipboard.h            files/file_clipboard.cpp
        files/file_operations.h           files/file_operations.cpp
        files/file_preview.h              files/file_preview.cpp
        files/folder_handler.h            files/folder_handler.cpp
        files/folder_item.h               files/folder_item.cpp
        files/folder_model.h              files/folder_model.cpp
        files/folder_views.h              files/folder_views.cpp
        files/gui_post.h
        files/image_ids.h
        files/image_provider.h            files/image_provider.cpp
        files/location.h                  files/location.cpp
        files/navigator.h                 files/navigator.cpp
        files/places_model.h              files/places_model.cpp
        files/recycle_bin.h               files/recycle_bin.cpp
        files/drag_drop.h                 files/drag_drop.cpp
        files/search_model.h              files/search_model.cpp
        files/selection_info.h            files/selection_info.cpp
        files/shell_actions.h             files/shell_actions.cpp
        files/shell_host_client.h         files/shell_host_client.cpp
        files/shell_namespace.h           files/shell_namespace.cpp
        files/shell_window.h              files/shell_window.cpp
        files/windows_search.h            files/windows_search.cpp
        files/zip_writer.h                files/zip_writer.cpp
        files/sexton_index_search.h       files/sexton_index_search.cpp
        ../shellhost/protocol.h           ../shellhost/protocol.cpp
)
# The generated type registrations include each QML_ELEMENT header by bare
# file name.
target_include_directories(sexton_files PUBLIC
    "${PROJECT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/files"
)
find_package(Qt6 REQUIRED COMPONENTS ZlibPrivate)
target_link_libraries(sexton_files
    PUBLIC  Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick sexton_app sexton_ui
    PRIVATE sexton_index_client ole32 oleaut32 shell32 shlwapi propsys user32 gdi32 advapi32 bcrypt
            # Qt's bundled zlib (z_ prefixed), for writing zip archives.
            Qt6::ZlibPrivate
)
target_compile_definitions(sexton_files PRIVATE SEXTON_SHELLHOST_EXE="sexton-shellhost.exe")
sexton_apply_qml_module(sexton_files)

find_package(Qt6 REQUIRED COMPONENTS Network)
# The seam to the other lanes (QML's `Host`), a library so the window test
# loads Main.qml with the same objects behind it as sexton.exe.
add_library(sexton_host STATIC
    integration.h integration.cpp
    single_instance.h single_instance.cpp
)
set_target_properties(sexton_host PROPERTIES AUTOMOC ON)
target_include_directories(sexton_host PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(sexton_host PUBLIC
    sexton_files sexton_filesplugin
    sexton_app sexton_appplugin
    sexton_ui sexton_uiplugin
    sexton_core sexton_coreplugin
    sexton_collections sexton_collectionsplugin
    sexton_inspector sexton_inspectorplugin
    sexton_history
    sexton_launcher
    sexton_archive
    sexton_index_client
    sexton_agentclient
    Qt6::Quick Qt6::QuickControls2 Qt6::Network
    user32 advapi32 shell32
)
add_dependencies(sexton_host sexton_7z)

qt_add_executable(sexton WIN32 main.cpp)
target_link_libraries(sexton PRIVATE sexton_host)
target_compile_definitions(sexton PRIVATE SEXTON_VERSION_STRING="${SEXTON_VERSION}")
sexton_apply_warnings(sexton)
sexton_apply_hardening(sexton)
# A manifest listed as a source: Qt then skips generating its own, which
# would conflict with this one at link time.
# uiAccess lets the Win-key hook replay input over elevated windows, but an
# exe carrying it only starts when signed and run from Program Files, so only
# the installer build turns it on.
option(SEXTON_UIACCESS "Embed uiAccess=true (signed, installed builds only)" OFF)
if(SEXTON_UIACCESS)
    file(READ "${PROJECT_SOURCE_DIR}/res/sexton.manifest" _sx_manifest)
    string(REPLACE "uiAccess=\"false\"" "uiAccess=\"true\"" _sx_manifest "${_sx_manifest}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sexton-uiaccess.manifest" "${_sx_manifest}")
    target_sources(sexton PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/sexton-uiaccess.manifest")
    # The linker's own UAC fragment says uiAccess="false" and mt refuses the merge.
    target_link_options(sexton PRIVATE /MANIFESTUAC:NO)
else()
    target_sources(sexton PRIVATE "${PROJECT_SOURCE_DIR}/res/sexton.manifest")
endif()
sexton_embed_resources(sexton "${PROJECT_SOURCE_DIR}/assets/sexton.ico" "Sexton")
add_dependencies(sexton sexton-shellhost)
foreach(helper sexton-elevate sexton-indexd)
    if(TARGET ${helper})
        add_dependencies(sexton ${helper})
    endif()
endforeach()
# The archive engine and its licences sit beside sexton.exe.
add_custom_command(TARGET sexton POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:sexton_7z>" "$<TARGET_FILE_DIR:sexton>"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${PROJECT_SOURCE_DIR}/third_party/nanazip/7-Zip-License.txt"
            "${PROJECT_SOURCE_DIR}/third_party/nanazip/NanaZip-License.md"
            "$<TARGET_FILE_DIR:sexton>"
    VERBATIM)

# Copies the Qt runtime beside sexton.exe so the build directory runs in
# place, without Qt on PATH.
sexton_deploy_qt(sexton)

install(TARGETS sexton RUNTIME DESTINATION .)
