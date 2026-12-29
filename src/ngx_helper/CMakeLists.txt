# SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
# SPDX-License-Identifier: GPL-3.0-or-later

# NVIDIA's neural rendering library only accepts calls from a module whose file name contains
# "nvngx.dll". This small library has such a name and passes the calls on.
add_library(ngx_helper SHARED ngx_helper.cpp ngx_helper.h ngx_helper.rc)
set_target_properties(ngx_helper PROPERTIES
    PREFIX ""
    OUTPUT_NAME "Rekka.nvngx"
    SUFFIX ".dll"
    INTERPROCEDURAL_OPTIMIZATION OFF)
target_include_directories(ngx_helper PRIVATE ${CMAKE_SOURCE_DIR}/src)

# The release is a single program file, so the library travels inside it and is written to the
# user's DLSS folder when it is needed.
set(NGX_HELPER_HEADER ${CMAKE_CURRENT_BINARY_DIR}/include/ngx_helper/ngx_helper_dll.h)
add_custom_command(
    OUTPUT ${NGX_HELPER_HEADER}
    COMMAND ${CMAKE_COMMAND} -DINPUT=$<TARGET_FILE:ngx_helper> -DOUTPUT=${NGX_HELPER_HEADER}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/EmbedBinary.cmake
    DEPENDS ngx_helper ${CMAKE_CURRENT_SOURCE_DIR}/EmbedBinary.cmake
    VERBATIM
)
add_custom_target(ngx_helper_header DEPENDS ${NGX_HELPER_HEADER})
add_library(ngx_helper_embedded INTERFACE)
target_include_directories(ngx_helper_embedded INTERFACE ${CMAKE_CURRENT_BINARY_DIR}/include)
add_dependencies(ngx_helper_embedded ngx_helper_header)
