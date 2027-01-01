<!--
SPDX-License-Identifier: GPL-3.0-or-later
-->

# Rekka — Technical Notes

Rekka (formerly Eden-RL) is a Windows x64 Nintendo Switch emulator based on
[Eden](https://git.eden-emu.dev/eden-emu/eden), as of
[October 8, 2026](https://git.eden-emu.dev/eden-emu/eden/commit/67bada77f8a43a90da2e94e89b8e7da73c256989). All graphics, frame-generation, and
low-latency features are experimental.

The primary engineering goals of Rekka are high-resolution graphical fidelity, clean shadow
rendering, steady 1% and 0.1% frame-time lows, and a cohesive native desktop UI. Its PGO profile
was recorded in *The Legend of Zelda: Tears of the Kingdom*, while its core features apply broadly
across Nintendo Switch titles.

In the graphics performance settings, pick the standard profile for upstream defaults or the
automatic profile to enable the tuned reserve, flow, pacing, shader-compile, and response controls.
Driver Low Latency / Boost remain custom opt-ins. Open the performance monitor from the in-game
top bar or the *View* menu for real-time graphs, bottleneck breakdowns, or CSV logging.

## Changes in 1.3.3

- The library has one moving background behind all of it. Before, the header and the list below it
  each showed their own, with a cut between them.
- The red streaks drift slowly by themselves. Only the particles follow the mouse.
- Small texts under the game covers are lighter.
- With the SDL audio engine, a game no longer goes silent when the menu music ends.
- The menu music plays on the output device that is chosen in the audio settings.

## Changes in 1.3.0

- The red background is drawn at the full resolution of the screen. Its light stands still, and
  particles float in front of it like in a fluid. The mouse pushes them around.
- A tune plays in the menus. *Settings > Rekka app > UI & Game List > Menu Music* switches it off.
- Rekka shows its window much sooner after it is started, and the loading screen comes up right
  after a click on *Play*.
- Switching turbo or slow speed off brings the normal speed limit back. Before, the game could stay
  at the wrong speed.

## Changes in 1.2.1

- Graphics commands are no longer misread while *Sync memory operations* is on. That could show wrong
  graphics or close the program.
- Memory that is still in use can no longer become read-only, which closed the program.
- Home and Capture presses on two controllers at the same moment no longer get mixed up.
- An impossibly large image from a broken command is left out instead of closing the program.

**Removed:** ten fixes that 1.2.0 had copied from other developers. Problems they solved may come
back: crashes or wrong graphics in Civilization VII and Disco Elysium, a hang at the start of
Borderlands 2, wrong graphics in Metal Gear Rising, faulty VP9 videos, and short stutters in games
that load many ASTC textures.

## Changes in 1.2.0

### Updated core
- The emulation core moved from Eden v0.2.1 to Eden's development version of October 8, 2026, with
  its fixes and additions, such as SDL3 controller support and better anti-aliased (MSAA) copies.
- The game list no longer has a compatibility column, and the core's own post-processing menu is
  off, because the *Graphics Suite* does that work (`ENABLE_RESHADE`).
- The *Balanced* performance profile is gone, because the core no longer has the middle level of GPU
  accuracy. A game that used it now uses *Quality*.
- Two settings start differently: *Airplane mode* is on, because many games need it to start, so
  switch it off to play online, and videos are decoded by the CPU, which fixes most cutscenes. A
  value you chose yourself stays.
- Stopping a game can no longer wait forever for the timing thread.
- Installing firmware cleans up its own temporary files.
- The command line is the same for both applications, see
  [docs/user/CommandLine.md](docs/user/CommandLine.md).

### Rekka's own names
- The source folders, build targets, build options (`REKKA_*`) and the program file (`rekka.exe`)
  carry Rekka's name. Your user folder, settings, saves, keys and mods stay where they are.
- The Android sources are renamed too. They are not built or tested for this release.

### Moving background
- A slow red light moves behind the library, the settings and the loading screen. It stops while a
  game runs, while Rekka is minimized or not in front, and when Windows animations are off.
  *Settings > Rekka app > UI & Game List > Moving Background* switches it off.

### Fixes
- Stop, Restart and closing the window no longer crash or freeze, also while shaders load, and the
  memory of the game is freed. Restart keeps the user and launch options.
- The speed limit you chose stays after a stop.
- Settings pages no longer overwrite each other or change values by being opened.
- A failed import or mod install keeps what was there before, and your own mod folders are never
  renamed.
- Folder names in any language and long paths work.
- Games go on when the audio device disappears, and the sound comes back with the next device.
- A damaged network packet can no longer crash a multiplayer room or its players, and only members
  of a room can send to it.
- Built-in GPU macros stay inside their tables whatever a game sends.

### New
- **Frame counter:** *Settings > Performance* and the *Graphics Suite* can show the real frame rate
  and the one with frame generation, such as `60/120`, in a corner of the picture (Vulkan).
- Frame generation can be switched on and off during a game.
- **Save backups:** *Back Up Save Data* and *Restore Save Data* in the menu of a game. Backups are
  in `save_backups` in the user folder. Restoring backs up the current save first.
- **Crash reports:** after a crash there is a small `.dmp` file in `crash_dumps` in the user folder.
  It stays on your computer. The last five are kept.
- A message in the status bar when the video memory is almost full (Vulkan).
- *Automatic* network adapter, and *Help > Check for a New Version*, which opens the release page.

## Summary of Changes Over Eden

### Memory Correctness (10 GB & 12 GB Layouts)
- Switching between two extended layouts (for example, 8 GB to 12 GB) now compares the exact layout
  and rebuilds backing memory instead of keeping the old allocation.
- The device memory manager's physical-to-device reverse table is dynamically sized from the real
  backing memory (rather than fixed 4/8 GB limits), and `Map`/`Unmap` bounds-check indices.
- `MainMemorySizeMax` and the 39-bit heap region expand from 8 GB to 12 GB.
- Under *12GB DRAM*, the application pool provides 10,643 MiB instead of 9,809 MiB (+834 MiB) while
  preserving the 1,083 MiB system pools.

### Large Textures, Shadow Maps & Vulkan Synchronization
- Texture-cache size arithmetic (level sizes, layer strides, guest and host sizes) uses 64-bit math
  to prevent 4 GB rollover on 8192+ shadow cascades.
- Images are never upscaled beyond the GPU's `maxImageDimension2D` or framebuffer limits; oversized
  targets remain at native resolution.
- VRAM eviction preserves newly GPU-drawn overlapping images and protects recently drawn targets
  (last 60 frames) except under critical VRAM pressure, reducing shadow flicker and stale cascades.
- Layered depth/color reinterpreting copies on GPUs without `VK_EXT_shader_stencil_export` (such as
  NVIDIA) allocate full multi-layer staging buffers with per-layer offsets.
- Depth blits always use nearest filtering per Vulkan specification.
- GPU-decoded texture uploads read only the image's exact byte size instead of the padded staging
  allocation.
- `WaitForIdle` records a scoped memory barrier so GPU writes are visible across passes (fixing
  briefly black surfaces such as water in TOTK, aligned with upstream Eden #4859).
- Graphics and compute pipelines track `WritesMemory()` (global memory, written storage buffers, or
  written storage images). `Scheduler::EndRenderPass()` and `RasterizerVulkan::DispatchCompute()`
  emit shader-write barriers only when a pass or dispatch actually writes memory, avoiding
  unnecessary full-GPU pipeline drains on read-only passes. `SignalReference()` and
  `TiledCacheBarrier()` do not force spurious full-GPU drains or desktop render-pass splits.
- *Settings > Debug > Log GPU Image Diagnostics* (off by default) rate-limits logging of refused
  upscales, evictions, and unmapped memory reads.

### Multi-Core Vulkan Recording & Frame Pacing
- **Multi-Core Command Recording:** Splits heavy Vulkan command-buffer recording
  across dedicated recorder threads on CPUs with 8+ hardware threads.
- **Pacing Coordination:** `Swapchain::AcquireNextImage()` accepts the display refresh rate and
  skips redundant CPU frame-pacing waits whenever NVIDIA Reflex driver pacing (`VK_NV_low_latency2`)
  is active or FIFO VSync already matches the monitor's refresh rate.
- **Vulkan Lifecycle Safety:** `Swapchain::DisableDriverPacing()` passes a valid
  `VkLatencySleepModeInfoNV` (`lowLatencyMode = VK_FALSE`) instead of `nullptr`, and
  `RendererVulkan::~RendererVulkan()` resets `StateTracker` dirty-flag pointers before draining the
  scheduler so shutdown never touches freed channel state.
- **Frame-Lifecycle Hardening (v1.1.0):** Deferred query-counter writes resolve their host
  addresses when they execute instead of when they are queued, NVIDIA low-latency driver calls are
  serialized with swapchain acquire/present, and GPU work is drained and joined before renderer
  teardown. Closing a per-game configuration restores the global configuration state, and graphics
  settings restore buttons that are absent from the persistent settings tab are guarded.

### Graphics Suite & Scene Capture
- Integrated ReShade-compatible post-processing chain (`effect_chain`, `scene_capture`,
  `scene_geometry`, `scene_camera`, `hud_capture`) with preset persistence and live tuning.
- Ships built-in ray-tracing, ambient-occlusion, bloom, color, sharpening, finishing, depth-view,
  and AI-upscaling effects.
- `SceneCapture` maintains a 10-slot shot pool prioritizing empty and format-matching slots so
  alternating 4K depth formats (`D16` / `D32`) stay resident without mid-gameplay allocation stalls.

### Dynamic Frame Generation
- Vulkan optical-flow frame generation accessible in the *Graphics Suite* and graphics performance
  settings (off by default, configurable per game).
- Supports dynamic target FPS (`30–360 FPS`) as well as `Up to 2x / 3x / 4x` caps, scene-change
  filtering, and HUD/interface preservation (`KeepInterface`).
- Adds presentation delay because the next frame must finish before interpolating between frames;
  pauses automatically while driver Low Latency / Boost is active.

### Ultra Low Latency Mode (Experimental)
- *Graphics > Ultra low latency* (off by default, best configured per game; requires multicore
  CPU emulation).
- Presents finished frames immediately instead of waiting for the next 60 Hz conductor tick while
  keeping game speed unchanged, limits Vulkan render-ahead, uses Mailbox/Immediate VSync, polls SDL
  controllers at ~1 ms on a dedicated high-priority thread, moves Joy-Con / Pro Controller rumble
  off the input thread, and aligns presentation to Windows 60/120 Hz display refreshes.

### Native Interface, Cheat Support & Multi-Module Text Patches
- Redesigned native UI shell with left navigation rail, hero banner, cover/list library views,
  redesigned Settings and per-game Properties dialogs, bidirectional Settings/Graphics Suite sync,
  and a windowed-mode in-game top bar.
- Standard Atmosphere-style cheat text files load from mod data locations. The built-in runtime **Cheat Editor** is still in development, so public builds gray out the *Cheats* entry points and omit the untested editor/backend.
- Applies IPSwitch `.pchtxt` and `.pchtxt.txt` patches from `atmosphere/contents/<title id>/exefs`
  for any loaded module matching `@nsobid` (controlled by the game's `SDMC` add-on checkbox).
- *Memory Layout* lists *12GB DRAM* without the legacy *(Unsafe)* tag.
- **Performance Monitor & Bottleneck Analyzer:** Customizable tabbed monitor with continuously
  scrolling FPS, frame-time, and VRAM graphs, latency and bottleneck breakdowns, and CSV recording.
  `src/rekka/render/rl_monitor.cpp` paints at ~30 Hz, fixes the main chart at 608x328 px (546x264 px
  plot, matching the in-game overlay) and the two compact charts at 300x176 px, keeps frame time on
  a fixed 0–100 ms scale with 16.7/33.3 ms reference lines, and lets FPS, VRAM, and counter ranges
  grow only when exceeded.

### Dual-Core Single-File Launcher & PGO
- `Rekka.exe` bundles both an AMD Zen 4/5 (`-march=znver4`, AVX-512) core and an x86-64-v3 (AVX2)
  core compressed with zlib level 9.
- On first launch, the launcher inspects CPUID + OS XSAVE state, extracts the fastest core into
  `.rekka-bin` (or reuses `.eden-rl-bin` if upgrading from an earlier Eden-RL build), forwards arguments/exit codes,
  and preserves portable `user\` folders and companion DLL loading.
- *System > CPU Optimization* (*Auto* / *AMD Zen 4/5* / *Compatible*) overrides selection on next
  launch.
- `src/common/pgo.h` periodically flushes LLVM profile counters in instrumented builds
  (`REKKA_PGO_INSTRUMENTED`) and compiles to no-ops in regular builds.

## Building

Windows build (`clang-cl` + ThinLTO + optional PGO):

```powershell
# Visual Studio 2022 (C++ workload), LLVM 20, CMake, Ninja, glslangValidator on PATH
.\tools\fork\build-windows-clangcl.ps1 -ProfData path\to\rekka.profdata
.\tools\fork\build-windows-clangcl.ps1 -ProfData path\to\rekka.profdata -Arch x86-64-v3 -BuildDir build-clangcl-v3
.\tools\fork\build-launcher.ps1 -Zen4Bin build-clangcl\bin\rekka.exe -V3Bin build-clangcl-v3\bin\rekka.exe -LLVM C:\path\to\LLVM
```

- Omit `-ProfData` for a standard ThinLTO release build.
- `-Arch x86-64-v3` expands to explicit AVX2/BMI2/FMA flags for `clang-cl`.
- Build scripts remap embedded `__FILE__` source paths to `C:/eden-rl` so release binaries do not
  embed local machine paths.

To record a PGO profile:

```powershell
.\tools\fork\build-windows-clangcl.ps1 -Instrument -ProfileDir C:\pgo -BuildDir build-pgo-gen
# play normally, exit Rekka, then merge:
llvm-profdata merge -o rekka.profdata C:\pgo\*.profraw
```

Other platforms build the same way as upstream Eden; see [docs/](docs/).

## License and Credit

GPL-3.0-or-later (see [LICENSE.txt](LICENSE.txt) and [LICENSES/](LICENSES/)). Rekka is based on
[Eden](https://git.eden-emu.dev/eden-emu/eden); full credit for the core emulator belongs to
the Eden, Sudachi, and yuzu developers. Please report Rekka issues on
[Phouydx/Rekka](https://github.com/Phouydx/Rekka/issues).

The menu tune (`dist/sounds/redline-menu.wav`) is an original work by
[Phouydx](https://github.com/Phouydx).
