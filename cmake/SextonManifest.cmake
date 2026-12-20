# Embed the manifest as a FILE, never as a /MANIFESTUAC value: CMake re-quotes
# link options and once produced a manifest with its attribute names swallowed
# (see Forge cmake/LwiManifest.cmake). :NO stops the linker generating a second
# manifest that could contradict PerMonitorV2, which the compositor depends on:
# every window rect it reads is a physical pixel.

function(sexton_embed_manifest target manifest)
    if(NOT MSVC)
        return()
    endif()

    target_link_options(${target} PRIVATE
        "/MANIFEST:EMBED"
        "/MANIFESTUAC:NO"
        "/MANIFESTINPUT:${manifest}"
    )
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${manifest}")
endfunction()
