# Exploit mitigations, following dockedconsole/cmake/DockHardening.cmake.
#
# /DEPENDENTLOADFLAG:0x800 (System32-only implicit imports) is NOT in the shared
# set: sexton.exe implicitly imports Qt6*.dll from its own directory and would
# fail to start. Nothing takes it yet.
#
# /Qspectre is detected rather than required: the Spectre-mitigated libs are not
# in a default Visual Studio install, and failing the configure over it reads
# like a code error.

set(SEXTON_SPECTRE_LIBS_FOUND FALSE)
if(MSVC AND DEFINED CMAKE_CXX_COMPILER)
    get_filename_component(_sexton_msvc_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    get_filename_component(_sexton_msvc_root "${_sexton_msvc_bin}/../../.." ABSOLUTE)
    if(EXISTS "${_sexton_msvc_root}/lib/spectre/x64")
        set(SEXTON_SPECTRE_LIBS_FOUND TRUE)
    endif()
endif()

function(sexton_apply_hardening target)
    if(NOT MSVC OR NOT SEXTON_HARDENING)
        return()
    endif()

    target_compile_options(${target} PRIVATE
        /GS
        /guard:cf
        /sdl
        /Gy /Gw
        /guard:ehcont
        $<$<BOOL:${SEXTON_SPECTRE_LIBS_FOUND}>:/Qspectre>
    )

    target_link_options(${target} PRIVATE
        /GUARD:CF
        /GUARD:EHCONT
        /DYNAMICBASE
        /HIGHENTROPYVA
        /NXCOMPAT
        /CETCOMPAT
        $<$<NOT:$<CONFIG:Debug>>:/OPT:REF>
        # Never ICF with Qt: identical-code folding merges moc-generated signal
        # functions with identical bodies, and a pointer-to-member connect() then
        # resolves to the wrong signal.
        $<$<NOT:$<CONFIG:Debug>>:/OPT:NOICF>
        /INCREMENTAL:NO
    )
endfunction()
