# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

add_executable(tests
    audio_core/sdl_sink.cpp
    common/bit_field.cpp
    common/cityhash.cpp
    common/container_hash.cpp
    common/fibers.cpp
    common/flow_field.cpp
    common/host_memory.cpp
    common/music_loop.cpp
    common/param_package.cpp
    common/range_map.cpp
    common/ring_buffer.cpp
    common/rl_xray.cpp
    common/rl_multicore.cpp
    common/rl_latency.cpp
    common/rl_metrics.cpp
    common/rl_refresh_lock.cpp
    common/scratch_buffer.cpp
    common/sparse_large_vector.cpp
    common/speed_mode.cpp
    common/undefined_fix.cpp
    common/unique_function.cpp
    common/user_import.cpp
    core/core_timing.cpp
    core/internal_network/network.cpp
    common/mod_install.cpp
    network/packet.cpp
    core/stop_restart.cpp
    video_core/effect_chain.cpp
    video_core/effect_library.cpp
    video_core/frame_counter.cpp
    video_core/macro_parameters.cpp
    video_core/memory_tracker.cpp
    video_core/oversized_image.cpp
    video_core/rl_motion_clock.cpp
    video_core/rl_motion_present.cpp
    video_core/rl_latency_state.cpp
    input_common/calibration_configuration_job.cpp
    shader_recompiler/vendor_workaround_pass.cpp
)

create_target_directory_groups(tests)

target_link_libraries(tests PRIVATE audio_core common core frontend_common input_common network video_core enet::enet)
target_link_libraries(tests PRIVATE ${PLATFORM_LIBRARIES} Catch2::Catch2WithMain SDL3::SDL3 Threads::Threads)

if (MSVC)
    # The one of the program, which sets how paths are turned into text
    target_sources(tests PRIVATE tests.rc)
    target_link_options(tests PRIVATE /MANIFEST:NO)
endif()

add_test(NAME tests COMMAND tests)

# needed for vma
if (NOT MSVC)
    target_compile_options(tests PRIVATE
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-conversion>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-variable>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-parameter>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-missing-field-initializers>)
endif()
