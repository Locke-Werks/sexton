# sexton-shellhost.exe: context menu handlers, icon and thumbnail extractors,
# Open with and property sheets run here, never in sexton.exe, so a crashing
# extension costs a helper restart rather than the window.
#
# Win32 only with a static CRT, so it starts even if the Qt DLLs beside it are
# broken, and it imports nothing a shell extension could have replaced. Not
# /DEPENDENTLOADFLAG:0x800: extensions load their own dependencies from their
# own directories, and that flag would break them.

add_executable(sexton-shellhost WIN32
    main.cpp
    host.cpp            host.h
    shell_ops.cpp       shell_ops.h
    protocol.cpp        protocol.h
)
target_include_directories(sexton-shellhost PRIVATE "${PROJECT_SOURCE_DIR}/src")
target_link_libraries(sexton-shellhost PRIVATE ole32 oleaut32 shell32 shlwapi user32 gdi32 advapi32)
sexton_apply_warnings(sexton-shellhost)
sexton_apply_hardening(sexton-shellhost)
set_property(TARGET sexton-shellhost PROPERTY
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
sexton_embed_manifest(sexton-shellhost "${CMAKE_CURRENT_SOURCE_DIR}/shellhost.manifest")
sexton_embed_resources(sexton-shellhost "${PROJECT_SOURCE_DIR}/assets/sexton.ico" "Sexton shell extension host")
install(TARGETS sexton-shellhost RUNTIME DESTINATION .)
