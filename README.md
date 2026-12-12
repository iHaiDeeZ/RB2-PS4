<p align="center">
  <img src="docs/images/banner.svg" width="100%" alt="Dragon Ball Raging Blast 2 for PS4">
</p>

<p align="center">
  <img alt="Build v00.02" src="https://img.shields.io/badge/build-v00.02-ffad35">
  <img alt="PS4 homebrew" src="https://img.shields.io/badge/PS4-homebrew-1f5fd6">
  <img alt="Xbox 360 static recompilation" src="https://img.shields.io/badge/Xbox%20360-static%20recomp-107c10">
  <img alt="Vulkan on Mesa RADV" src="https://img.shields.io/badge/Vulkan-Mesa%20RADV-d64545">
  <a href="LICENSE"><img alt="BSD 3-Clause license" src="https://img.shields.io/badge/license-BSD--3--Clause-c4c6cc"></a>
</p>

<p align="center">
  <a href="#getting-started"><b>Install on PS4</b></a> ·
  <a href="#build-it-yourself">Build it yourself</a> ·
  <a href="#your-files">Your files</a> ·
  <a href="#status">Status</a> ·
  <a href="#credits">Credits</a>
</p>

## Overview

This port takes the Xbox 360 version of **Dragon Ball Raging Blast 2** and recompiles its PowerPC code for the PS4’s Jaguar CPU. It uses WistfulHopes’ function map for the game and the PS4 ReXGlue runtime from the Gears of War 2 port. The runtime translates Xbox 360 graphics commands to Vulkan through Mesa RADV.

## Status

**v00.02 is a hardware test build.** The PS4 executable linked, the app package passed integrity checks, and the app and data files were uploaded to a PS4 and checked against their local sizes. Boot, controller input, audio and a full battle still need confirmation on hardware.

## Getting started

You need a PS4 that can install homebrew packages and the two outputs from the build below.

1. Copy the entire `out/RB2` folder to `/data/` on the PS4. Check that `default.xex` is directly inside `/data/RB2/`.
2. Copy the package from `out/app/` to `/data/pkg/` and install it with your package installer. The PS4 title ID is `DBRB00002`.
3. Launch **Dragon Ball Raging Blast 2**. If startup stops, look in `/data/RB2/logs/` for the runtime log.

## Build it yourself

Use your own extracted **USA Xbox 360 disc**, title ID `4E4D0826`, media ID `45ACA4A0`, executable version `0.0.0.4`. The generator checks the SHA-256 of `default.xex` before applying the function map.

The scripts run in WSL with Bash, Python 3 with Pillow, rsync, CMake and Ninja. They use the prepared [Gears of War 2 PS4 build environment](https://github.com/iHaiDeeZ/Gears-of-War-2-PS4) for ps4-kit and the PS4 runtime, and the [Vigilante 8 Arcade PS4 tools](https://github.com/iHaiDeeZ/Vigilante-8-Arcade-PS4) for the host generator and content extraction.

| Build dependency | Default location | Override |
| --- | --- | --- |
| PS4 toolchain | `~/ps4-kit` | `PS4_KIT` |
| Gears build tree with patched SDK and branch-fix script | `~/gow2-build` | `GOW2_WORK` |
| ReXGlue host generator | `~/vig8-build/src/rexglue-host/out/linux-amd64/rexglue` | `REXGLUE` |
| Content extraction scripts | `~/vig8-build/proj/scripts` | `VIG8_TOOLS` |

Run these commands from the root of this repository. Set `RB2_GAME` to the directory containing `default.xex`, `nxeart` and `data/`. If you have DLC, set `RB2_DLC` to the directory containing your title’s `00000002` package files.

```bash
export RB2_GAME="/path/to/extracted-disc"
# Optional
# export RB2_DLC="/path/to/4E4D0826/00000002"

bash ps4/codegen.sh
bash ps4/build.sh
bash ps4/package.sh stage
bash ps4/package.sh
```

The staging step prepares `out/RB2/` with your disc files and any supplied DLC. The final step writes the separate app package to `out/app/`.

## Your files

| PS4 path | Contents |
| --- | --- |
| `/data/pkg/` | App package for installation |
| `/data/RB2/default.xex` | Original Xbox 360 executable loaded at startup |
| `/data/RB2/data/X360/` | Battle archives, movies and sound |
| `/data/RB2/content/` | Optional DLC in the runtime’s installed-content layout |
| `/data/RB2/logs/` | Runtime logs |

## Credits

- [WistfulHopes/RB2](https://github.com/WistfulHopes/RB2) for the original recompilation project and function map.
- [ReXGlue](https://github.com/rexglue/rexglue-sdk) for the static recompiler and runtime.
- [Gears of War 2 PS4](https://github.com/iHaiDeeZ/Gears-of-War-2-PS4) and [Vigilante 8 Arcade PS4](https://github.com/iHaiDeeZ/Vigilante-8-Arcade-PS4) for the PS4 build environment and tooling.
- [dlmalloc](https://gee.cs.oswego.edu/dl/html/malloc.html) and [REBlue](https://github.com/rexglue/reblue) for the allocator and its integration in the upstream desktop project.

See the [repository license](LICENSE) for source redistribution terms.
