# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

add_library(reshadefx STATIC
    effect_codegen_spirv.cpp
    effect_expression.cpp
    effect_lexer.cpp
    effect_parser_exp.cpp
    effect_parser_stmt.cpp
    effect_preprocessor.cpp
    effect_symbol_table.cpp
)

target_compile_features(reshadefx PUBLIC cxx_std_17)
target_include_directories(reshadefx SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(reshadefx PRIVATE SPIRV-Headers::SPIRV-Headers)

if (MSVC)
    target_compile_options(reshadefx PRIVATE /W0)
else()
    target_compile_options(reshadefx PRIVATE -w)
endif()
