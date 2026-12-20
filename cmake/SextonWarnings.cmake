# House warning set, matching dockedconsole and Forge. /WX is CI-only.
#
# QT_NO_KEYWORDS is here rather than per target because C++/WinRT headers and
# Qt's lowercase `signals`/`slots`/`emit` macros collide. Q_SIGNALS, Q_SLOTS and
# Q_EMIT everywhere instead.

function(sexton_apply_warnings target)
    if(NOT MSVC)
        return()
    endif()

    target_compile_options(${target} PRIVATE
        /W4
        /permissive-
        /Zc:__cplusplus
        /Zc:preprocessor
        /Zc:inline
        /Zc:throwingNew
        /utf-8
        /EHsc
        /bigobj
        # Qt and SDK headers are included with angle brackets; their warnings
        # (C4702 in qvariant.h at /W4, for one) are not ours to fix.
        /external:anglebrackets
        /external:W0
        # C4702 is a code-generation warning reported at the instantiation
        # site, which /external cannot attribute back to the Qt header that
        # causes it (qvariant.h).
        /wd4702
        $<$<BOOL:${SEXTON_WERROR}>:/WX>
    )

    target_compile_definitions(${target} PRIVATE
        _CRT_SECURE_NO_WARNINGS
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        UNICODE
        _UNICODE
        QT_NO_KEYWORDS
    )
endfunction()
