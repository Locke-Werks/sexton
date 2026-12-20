# Qt's bin is not on PATH on the build machines, so nothing may rely on it.
#
# sexton_add_test(NAME <name> COMMAND <cmd...> [ENVIRONMENT <var=op:value>...])
#   add_test() plus PATH prepended with Qt's bin, so a test exe finds the Qt
#   DLLs without windeployqt, and Qt's plugins found through QT_PLUGIN_PATH
#   (windeployqt'd exes in the same dir would otherwise point it at theirs).
#
# sexton_deploy_qt(<target>)
#   windeployqt after every build, so the exe runs from the build dir.

function(sexton_add_test)
    cmake_parse_arguments(T "" "NAME;TIMEOUT" "COMMAND;ENVIRONMENT" ${ARGN})
    add_test(NAME ${T_NAME} COMMAND ${T_COMMAND})
    if(NOT T_TIMEOUT)
        set(T_TIMEOUT 180)
    endif()
    set_tests_properties(${T_NAME} PROPERTIES
        ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${QT6_INSTALL_PREFIX}/${QT6_INSTALL_BINS};QT_PLUGIN_PATH=set:${QT6_INSTALL_PREFIX}/${QT6_INSTALL_PLUGINS};QT_FORCE_STDERR_LOGGING=set:1;${T_ENVIRONMENT}"
        TIMEOUT ${T_TIMEOUT}
    )
endfunction()

find_program(SEXTON_WINDEPLOYQT windeployqt
    HINTS "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_BINS}" "${Qt6_DIR}/../../../bin")

function(sexton_deploy_qt target)
    if(NOT SEXTON_WINDEPLOYQT)
        message(WARNING "windeployqt not found; ${target} will not run outside a Qt environment")
        return()
    endif()
    # Every deployed exe shares one output dir; two windeployqt runs at once
    # race on the same files and fail, so chain them into a sequence.
    get_property(prev GLOBAL PROPERTY SEXTON_LAST_DEPLOYED)
    if(prev AND TARGET ${prev})
        add_dependencies(${target} ${prev})
    endif()
    set_property(GLOBAL PROPERTY SEXTON_LAST_DEPLOYED ${target})
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${SEXTON_WINDEPLOYQT}" --no-translations --no-system-d3d-compiler --no-opengl-sw
                --qmldir "${PROJECT_SOURCE_DIR}/src" "$<TARGET_FILE:${target}>"
        COMMENT "windeployqt ${target}"
        VERBATIM
    )
endfunction()
