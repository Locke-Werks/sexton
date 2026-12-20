# SPDX-License-Identifier: GPL-3.0-or-later
# Store + Tracer with no Qt, so the index service can host them without pulling
# in a GUI stack. Included by history/CMakeLists.txt, and by the index lane when
# it is built on its own.
if(NOT TARGET sexton_history_core)
    set(_sx_hist_dir "${CMAKE_CURRENT_LIST_DIR}")
    add_library(sexton_history_core STATIC
        ${_sx_hist_dir}/include/sexton/history.h
        ${_sx_hist_dir}/store.cpp
        ${_sx_hist_dir}/tracer.cpp
    )
    target_include_directories(sexton_history_core PUBLIC ${_sx_hist_dir}/include)
    target_compile_features(sexton_history_core PUBLIC cxx_std_23)
    target_compile_definitions(sexton_history_core PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(sexton_history_core PRIVATE tdh advapi32 shell32 ole32)
endif()
