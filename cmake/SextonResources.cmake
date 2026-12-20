# Icon and VERSIONINFO for sexton.exe and its helpers. The icon is declared
# first as IDI_APPICON 1 so Explorer uses it as the file icon. Until
# assets/sexton.ico exists the resource carries version info alone, so a
# fresh checkout still builds.

function(sexton_embed_resources target icon description)
    if(EXISTS "${icon}")
        file(TO_CMAKE_PATH "${icon}" _icon)
        set(SEXTON_ICON_LINE "IDI_APPICON ICON \"${_icon}\"")
    else()
        set(SEXTON_ICON_LINE "// no icon yet: ${icon} does not exist")
    endif()
    set(SEXTON_RES_NAME "${target}")
    set(SEXTON_RES_DESCRIPTION "${description}")
    set(rc "${CMAKE_CURRENT_BINARY_DIR}/${target}.rc")
    configure_file("${PROJECT_SOURCE_DIR}/res/sexton.rc.in" "${rc}" @ONLY)
    target_sources(${target} PRIVATE "${rc}")
    if(EXISTS "${icon}")
        set_property(SOURCE "${rc}" APPEND PROPERTY OBJECT_DEPENDS "${icon}")
    endif()
endfunction()
