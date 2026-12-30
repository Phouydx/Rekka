# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# Rekka's ReShade FX compiler. Eden has its own, newer copy (target reshadefx) with the same header
# and type names, so this one lives in its own folder and namespace.
add_library(rl_reshadefx STATIC
    rl_reshadefx/effect_codegen_spirv.cpp
    rl_reshadefx/effect_expression.cpp
    rl_reshadefx/effect_lexer.cpp
    rl_reshadefx/effect_parser_exp.cpp
    rl_reshadefx/effect_parser_stmt.cpp
    rl_reshadefx/effect_preprocessor.cpp
    rl_reshadefx/effect_symbol_table.cpp
)

target_compile_features(rl_reshadefx PUBLIC cxx_std_17)
target_include_directories(rl_reshadefx SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(rl_reshadefx PRIVATE SPIRV-Headers::SPIRV-Headers)

if (MSVC)
    target_compile_options(rl_reshadefx PRIVATE /W0)
else()
    target_compile_options(rl_reshadefx PRIVATE -w)
endif()

if (NOT MSVC)
    # One huge function fills the table of built-in functions: Clang needs many minutes for it at -O3.
    set_source_files_properties(rl_reshadefx/effect_symbol_table.cpp PROPERTIES COMPILE_OPTIONS "-O0")
endif()
