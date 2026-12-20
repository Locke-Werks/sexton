# Sexton.Ui: the theme singleton, the controls every view is built from, and
# SmoothWheel. Static, linked into sexton.exe and the UI tests.

set_source_files_properties(Theme.qml Metrics.qml Format.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
qt_add_qml_module(sexton_ui
    URI Sexton.Ui
    VERSION 1.0
    OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/qml/Sexton/Ui"
    STATIC
    QML_FILES
        Theme.qml
        Metrics.qml
        Format.qml
        GlyphSet.qml
        Glyph.qml
        SmoothWheel.qml
        AppWindow.qml
        Label.qml
        ToolButton.qml
        ToolBar.qml
        TextField.qml
        SearchField.qml
        Button.qml
        CheckBox.qml
        ComboBox.qml
        DataTable.qml
        SplitPane.qml
        InlineMessage.qml
        EmptyState.qml
        Dialog.qml
        PropertyList.qml
        StatusBar.qml
        Menu.qml
        MenuItem.qml
        MenuSeparator.qml
        TextArea.qml
        KindMark.qml
        Core.qml
        FocusRing.qml
        TitleBar.qml
        WindowButton.qml
    SOURCES
        include/sexton/ui/kinds.h kinds.cpp
        include/sexton/ui/systemlook.h systemlook.cpp
        include/sexton/ui/filelistitem.h filelistitem.cpp
)
target_include_directories(sexton_ui PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/sexton/ui")
# Cascadia Mono for numbers, at :/sexton/fonts; main() registers every font
# found there.
qt_add_resources(sexton_ui "sexton_fonts"
    PREFIX "/sexton/fonts"
    BASE "${PROJECT_SOURCE_DIR}/res/fonts"
    FILES
        "${PROJECT_SOURCE_DIR}/res/fonts/CascadiaMono-Regular.ttf"
        "${PROJECT_SOURCE_DIR}/res/fonts/CascadiaMono-SemiBold.ttf"
)
target_link_libraries(sexton_ui PUBLIC Qt6::Quick Qt6::Qml Qt6::QuickControls2)

# qt_add_qml_module makes several targets per module (library, plugin, its
# init object, resource object libraries); every one linked into a hardened
# exe needs the same /guard flags.
function(sexton_apply_qml_module target)
    set(candidates ${target} ${target}plugin ${target}plugin_init)
    foreach(n RANGE 0 8)
        list(APPEND candidates ${target}_resources_${n})
    endforeach()
    foreach(t IN LISTS candidates)
        if(TARGET ${t})
            get_target_property(type ${t} TYPE)
            if(type MATCHES "LIBRARY$")
                sexton_apply_hardening(${t})
            endif()
        endif()
    endforeach()
    sexton_apply_warnings(${target})
endfunction()
sexton_apply_qml_module(sexton_ui)

# The 200,000-row frame-time check for FileListItem. Needs a GPU and a
# desktop session, so it is labelled and kept out of the files.* set.
if(SEXTON_BUILD_TESTS)
    qt_add_executable(sexton_ui_listperf tests/listperf.cpp)
    target_link_libraries(sexton_ui_listperf PRIVATE sexton_ui sexton_uiplugin Qt6::Quick)
    sexton_add_test(NAME ui.filelist_perf COMMAND sexton_ui_listperf)
    set_tests_properties(ui.filelist_perf PROPERTIES LABELS "gui;perf" TIMEOUT 120
        ENVIRONMENT "PATH=$<TARGET_FILE_DIR:Qt6::Core>;$ENV{PATH}")
endif()
