# rb2 - Dragon Ball Raging Blast 2 Recompiled

Recompiled using the [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk)

## Setup

1. Ensure REXSDK is set properly in your environment - see [ReXGlue SDK](https://github.com/rexglue/rexglue-sdk) for more info
1. Extract to `assets`
1. Run cmake configure
1. Run re2_codegen utility target from cmake
1. Run cmake build for re2
1. Launch with first argument pointing to the assets folder

## PS4 test build

The PS4 target uses the supplied USA disc (Xbox title 4E4D0826, media 45ACA4A0, version 0.0.0.4). It runs the recompiled guest file and heap routines through the PS4 ReXGlue runtime. The game mounts from `/data/RB2`, marketplace content mounts from `/data/RB2/content`, and runtime logs go under `/data/RB2/logs`.

From this checkout in WSL, use the local [Gears of War 2 PS4](https://github.com/iHaiDeeZ/Gears-of-War-2-PS4) build environment, the Vigilante 8 host generator and content tools, and ps4-kit with its large-package PkgTool. The scripts default to the existing tool locations on this machine.

```bash
bash ps4/codegen.sh
bash ps4/build.sh
bash ps4/package.sh stage
bash ps4/package.sh
```

Copy the generated `out/RB2` folder into `/data/` on the console so the executable is at `/data/RB2/default.xex`. Install the separate app package from `out/app/` with PS4 title ID `DBRB00002`. The first hardware test is to launch the app, reach the title screen, and complete a battle with picture, sound and controller input.

## Credits

- [ReXGlue](https://github.com/rexglue/rexglue-sdk) for the recompilation tools.
- [dlmalloc](https://gee.cs.oswego.edu/dl/html/malloc.html) for the heap allocator.
- [REBlue](https://github.com/rexglue/reblue) for the dlmalloc setup.
