# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# The .rc file belongs to the program: in the rekka-room library the linker would skip it.
add_executable(rekka_room_standalone rekka_room_standalone.cpp ../dedicated_room/rekka_room.rc)

set_target_properties(rekka_room_standalone PROPERTIES OUTPUT_NAME "rekka-room")

target_link_libraries(rekka_room_standalone PRIVATE rekka-room)

if(UNIX AND NOT APPLE)
    install(TARGETS rekka_room_standalone RUNTIME DESTINATION "${CMAKE_INSTALL_PREFIX}/bin")
endif()

if (REKKA_STATIC_ROOM)
    target_link_options(rekka_room_standalone PRIVATE "-static")
endif()

create_target_directory_groups(rekka_room_standalone)
