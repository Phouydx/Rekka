<!--
SPDX-License-Identifier: GPL-3.0-or-later
-->

<p align="center">
  <img alt="Rekka icon: the Japanese character for fire, drawn as red flames" src="dist/rekka.ico" width="200">
</p>

<h1 align="center">Rekka</h1>

<h4 align="center">
A Windows x64 Nintendo Switch emulator based on <a href="https://git.eden-emu.dev/eden-emu/eden">Eden</a>,
featuring a redesigned native interface, dynamic frame generation, an integrated graphics suite,
multi-core Vulkan command recording, 10 GB / 12 GB memory fixes, large-texture stability improvements,
standard cheat-file compatibility, and two PGO-optimized CPU cores in a single executable.
</h4>

<p align="center">
  <img alt="License: GPL-3.0-or-later" src="https://img.shields.io/badge/license-GPL--3.0--or--later-blue">
  <img alt="Platform: Windows x64" src="https://img.shields.io/badge/platform-Windows%20x64-lightgrey">
  <img alt="Based on Eden, October 8, 2026" src="https://img.shields.io/badge/based%20on-Eden%20(2026--10--08)-red">
</p>

<p align="center">
  <a href="https://github.com/Phouydx/Rekka/releases/latest">Download</a> |
  <a href="#screenshots">Screenshots</a> |
  <a href="#features">Features</a> |
  <a href="#requirements">Requirements</a> |
  <a href="#installation">Installation</a> |
  <a href="FORK.md">Technical Notes</a> |
  <a href="#building">Building</a> |
  <a href="#license">License</a>
</p>

---

> Rekka (formerly Eden-RL) is an independent Nintendo Switch emulator project based on
> [Eden](https://git.eden-emu.dev/eden-emu/eden), as of October 8, 2026. It is not affiliated with or supported by
> the Eden team — please report bugs and feedback
> [here](https://github.com/Phouydx/Rekka/issues). Graphics, frame-generation, and
> low-latency features are experimental, so back up your saves and settings before testing. Rekka
> reads and writes Eden's standard user directory, so existing saves, keys, firmware, mods, and
> shader caches carry over seamlessly.

Rekka focuses on high-resolution graphical fidelity, stable 1% and 0.1% frame-time lows, clean
shadow rendering, and a cohesive native desktop experience. Its PGO profile was trained on
*The Legend of Zelda: Tears of the Kingdom*, while its core renderer, UI, memory, mod, cheat, and
monitoring features work across the Nintendo Switch library.

Rekka does **not** include games, encryption keys, or firmware.

## Screenshots

<table>
  <tr>
    <td><img alt="Library with game covers and the last played game at the top" src="docs/images/library.png"></td>
    <td><img alt="Performance settings" src="docs/images/settings.png"></td>
  </tr>
  <tr>
    <td><img alt="Graphics Suite with frame generation switched on" src="docs/images/graphics-suite.png"></td>
    <td><img alt="A game starting, with the in-game bar at the top" src="docs/images/game-bar.png"></td>
  </tr>
</table>

The games shown are made-up examples.

## Features

### Redesigned Native Interface
- **Redesigned Shell:** Dark charcoal and red interface featuring a left navigation rail, hero
  banner, cover and list game-library views, and a dedicated native Settings screen.
- **Unified Per-Game Properties:** Per-game configuration redesigned to match the main Settings
  layout, with live synchronization between Settings and Graphics Suite controls.
- **In-Game Top Bar:** Compact windowed-mode toolbar providing one-click Pause/Resume, Restart,
  Stop, Graphics Suite, Cheats, Game Properties, Settings, Monitor, Screenshot, Fullscreen,
  Online, and full menu access (auto-hides in fullscreen and in the Library).
- **Moving Background:** One red light drifts slowly behind the whole library, the settings menu, and
  the loading screen, and the mouse pushes the particles in it around. It stops while a game runs or
  Rekka is not in front, and can be switched off.
- **Menu Music:** An original tune plays in the menus and ends when a game starts. It can be switched
  off next to the moving background, under *Settings > Rekka app > UI & Game List*.
- **Theme Support:** Defaults to a custom dark theme on Windows while retaining all upstream themes
  under *Settings > General > UI*.

### Dynamic Frame Generation
- **Optical-Flow Frame Generation (Vulkan):** Generates intermediate frames from finished frames
  with configurable dynamic target FPS (`30–360 FPS`) or multiplier caps (`Up to 2x / 3x / 4x`),
  automatic scene-change detection, and even pacing for non-divisor frame rates.
- **On-Screen Frame Counter:** Shows the real frame rate and the one with generated frames, such as
  `60/120`, in a corner of your choice (*Settings > Performance* or the Graphics Suite).
- **Interface Preservation (`KeepInterface`):** Captures and composites game HUD/UI layers cleanly
  so menus and overlays stay sharp alongside generated frames and post-processing effects.

### Integrated Graphics Suite
- **Live Shader & Preset Pipeline:** Built-in ReShade-compatible post-processing chain with preset
  management and real-time tweaking inside the Graphics Suite panel.
- **Built-In Effects:** Includes ray-tracing, ambient-occlusion, bloom, color, sharpening,
  finishing, depth-view, and AI-upscaling effects.
- **Stable 4K Scene Capture:** Expanded depth-capture shot pooling keeps alternating depth formats
  (such as `D16` and `D32`) resident without mid-gameplay 4K image reallocation stalls.

### Vulkan Renderer, Performance & Frame Pacing
- **Multi-Core Vulkan Command Recording:** Splits heavy command-buffer recording
  across dedicated worker threads on 8+ thread CPUs.
- **Selective GPU Synchronization:** Tracks shader storage/image writes per graphics and compute
  pipeline so render-pass and compute write barriers fire only when needed, avoiding unnecessary
  full-pipeline stalls while preserving visual correctness (including water/surface `WaitForIdle`
  fixes).
- **Graphics Performance Profiles & Driver Pacing:** Choose the automatic or standard profile, or
  fine-tune individual controls in custom mode. Supports
  NVIDIA Reflex (`VK_NV_low_latency2`) driver pacing and avoids stacking redundant CPU frame pacing
  over Reflex or refresh-matched FIFO VSync.
- **Ultra Low Latency Mode (Experimental):** Optional per-game low-latency presentation path with
  1 ms threaded SDL controller polling, dedicated off-thread Joy-Con / Pro Controller rumble, and
  60/120 Hz Windows display refresh alignment.
- **Vulkan Frame-Lifecycle Hardening:** Deferred GPU query counter writes resolve their host
  addresses when they execute, NVIDIA low-latency driver calls are serialized with swapchain
  acquire/present, and GPU work is drained before renderer teardown. Closing a per-game
  configuration no longer leaks state into the persistent graphics settings page.

### Large Textures, Shadows & 10 GB / 12 GB Memory
- **True 10 GB & 12 GB DRAM Layouts:** Switching between extended layouts properly rebuilds backing
  memory, dynamically sizes the device reverse-mapping table with bounds checking, expands the
  39-bit heap region to 12 GB, and provides a 10,643 MiB application pool on 12 GB (+834 MiB).
- **64-Bit Texture Cache & Shadow Fixes:** 64-bit image size math prevents 4 GB overflow at extreme
  shadow resolutions (e.g. 8192+), clamps upscaling to GPU limits, protects recently GPU-drawn
  targets from premature eviction, fixes layered depth/color copies on NVIDIA GPUs without
  `VK_EXT_shader_stencil_export`, enforces nearest filtering on depth blits, and fixes padded
  GPU-decoded texture upload sizes.
- **Optional GPU Diagnostics:** *Settings > Debug > Log GPU Image Diagnostics* (off by default) logs
  refused upscales, evictions, and unmapped GPU/memory reads.

### Mods, Cheats & Diagnostics
- **Standard Cheat-File Support:** Loads Atmosphere-style cheat text files from a game's mod data
  location. Cheat-containing mods can be enabled or disabled through the game's add-on selection.
- **Multi-Module IPSwitch Patching:** Loads `.pchtxt` and `.pchtxt.txt` text patches from
  `atmosphere/contents/<title id>/exefs` for any loaded module matching `@nsobid` (toggleable via
  the game's `SDMC` add-on checkbox).
- **Save Backups:** *Back Up Save Data* and *Restore Save Data* in the right-click menu of a game.
- **Local Crash Reports:** A small `.dmp` file in the `crash_dumps` user folder, which stays on your
  computer unless you attach it to a bug report.
- **Performance Monitor & Bottleneck Analyzer:** Real-time overlay plus a customizable tabbed
  graph window with continuously scrolling FPS, frame-time, and VRAM charts, render/present
  latency, per-stage bottleneck analysis (CPU, GPU, render thread, worker, shaders), and local
  CSV logging. The main page pairs one large chart with two compact ones at fixed sizes that
  match the in-game overlay, plots frame time on a fixed 0–100 ms scale with 16.7 ms and 33.3 ms
  reference lines, and uses a muted graphite palette with a warm amber primary line.

### Dual-Core Single-File Launcher (PGO + ThinLTO)
- **Two Optimized Cores, One Executable:** `Rekka.exe` embeds both an AMD Zen 4/5 (`-march=znver4`,
  AVX-512) core and an x86-64-v3 (AVX2, BMI2, FMA) core compiled with `clang-cl`, ThinLTO, and PGO.
- **Automatic CPU Dispatch:** On first run, the launcher inspects CPUID + OS XSAVE state, extracts
  the fastest supported core into a local cache folder (`.rekka-bin`), and launches it immediately
  on subsequent runs. Override anytime under *System > CPU Optimization* (*Auto*, *AMD Zen 4/5*,
  *Compatible*).
- **Portable & Companion-DLL Friendly:** Supports both portable `user\` folders and `%APPDATA%\eden`
  and runs with the install directory as working directory so companion DLLs placed beside
  `Rekka.exe` work cleanly.

### In Development
- **Mod Translator (TOTK):** Built-in cross-version Mod Translator support for *The Legend of Zelda:
  Tears of the Kingdom* mods and code plugins is currently in development (previewed under the
  *Mods* item below *Settings* in the navigation rail).
- **Cheat Editor:** Built-in runtime cheat creation, editing, and per-cheat toggling is currently in
  development. The public build shows the *Cheats* entry as a grayed in-development placeholder;
  standard cheat files continue to load normally.

## Downloads

Download the latest Windows release from the
[Releases page](https://github.com/Phouydx/Rekka/releases/latest).

| File | What it is |
| --- | --- |
| `Rekka.exe` | The whole emulator in one file, for all supported processors. Nothing to extract or install. |

## Requirements

- Windows 10/11 (64-bit) on a CPU with x86-64-v3 (AVX2, BMI2, FMA) or better (AMD Zen 4/5 uses the
  dedicated AVX-512 core automatically)
- A Vulkan-capable GPU with an up-to-date graphics driver
- The [Microsoft Visual C++ 2015-2022 Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe)

## Installation

1. Put `Rekka.exe` into a folder of its own that you can write to. To update, replace the old
   `Rekka.exe` there.
2. Run `Rekka.exe`. On first launch it unpacks the fastest CPU core for your machine into
   `.rekka-bin` (once, a few seconds) and starts Rekka. Subsequent launches start immediately.
3. Existing keys, firmware, saves, mods, and shader caches in `%APPDATA%\eden` are picked up
   automatically. For a portable install, place a `user` folder next to `Rekka.exe`.
4. Only change *Settings > System > Memory Layout* when a game or mod requires it (for example,
   *12GB DRAM* for 12 GB TOTK mods), then restart the game.

Leave *CPU Optimization* on **Auto** unless benchmarking.

### Windows SmartScreen Notice

Because release builds are not code-signed, Windows SmartScreen may display *"Windows protected your
PC"* on first launch. Verify the file's SHA-256 hash in PowerShell before running:

```powershell
Get-FileHash .\Rekka.exe -Algorithm SHA256
```

Compare the hash with the release notes, then choose *More info > Run anyway*. Only download Rekka
from this repository.

## Building

Rekka builds on Windows with Visual Studio 2022 (C++ workload), LLVM 20 (`clang-cl`), CMake 3.31 or newer, Ninja,
and `glslangValidator` (Vulkan SDK):

```powershell
# Zen 4/5 core (add -ProfData path\to\rekka.profdata for PGO)
.\tools\fork\build-windows-clangcl.ps1

# Compatible x86-64-v3 (AVX2) core
.\tools\fork\build-windows-clangcl.ps1 -Arch x86-64-v3 -BuildDir build-clangcl-v3

# Single-file dual-core launcher (outputs Rekka.exe)
.\tools\fork\build-launcher.ps1 -Zen4Bin build-clangcl\bin\rekka.exe -V3Bin build-clangcl-v3\bin\rekka.exe -LLVM C:\path\to\LLVM
```

See [FORK.md](FORK.md#building) for PGO profile recording, path remapping details, and full technical
notes. Other platforms follow upstream Eden's build instructions in [docs/](docs/).

## Issues and Contributing

Report bugs on the [issue tracker](https://github.com/Phouydx/Rekka/issues) with your Rekka build,
CPU/GPU model, graphics driver version, and log file (`user\log\rekka_log.txt` or
`%APPDATA%\eden\log\rekka_log.txt`). For code contributions, see [CONTRIBUTING.md](CONTRIBUTING.md).

## License

GPL-3.0-or-later. See [LICENSE.txt](LICENSE.txt) and [LICENSES/](LICENSES/).
Rekka is based on [Eden](https://git.eden-emu.dev/eden-emu/eden); full credit for the core
emulator goes to the Eden, Sudachi, and yuzu developers.

The menu tune is an original work by [Phouydx](https://github.com/Phouydx).
