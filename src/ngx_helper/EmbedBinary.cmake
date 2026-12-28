# SPDX-FileCopyrightText: Copyright 2026 Eden-RL contributors
# SPDX-License-Identifier: GPL-3.0-or-later

# Writes INPUT as a byte array into the header OUTPUT.
file(READ "${INPUT}" content HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," content "${content}")
file(WRITE "${OUTPUT}" "#pragma once\ninline constexpr unsigned char NGX_HELPER_DLL[]{${content}};\n")
