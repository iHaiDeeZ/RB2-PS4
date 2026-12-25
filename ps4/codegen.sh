#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
work=${RB2_WORK:-$HOME/rb2-build}
game=${RB2_GAME:-"$root/../PAL"}
generator=${REXGLUE:-$HOME/vig8-build/src/rexglue-host/out/linux-amd64/rexglue}
mkdir -p "$work/codegen/game"
cd "$work/codegen"
echo "a43d7fa4404041deb82ecabb32a22d639b96dac351d4269114a7bc395e1b8973  $game/default.xex" | sha256sum -c -
cp "$game/default.xex" game/default.xex
# The PC map targets a different executable. Discover PAL functions from this disc.
cp "$root/ps4/pal-functions.toml" functions.toml
ulimit -c 0
cat > rb2_manifest.toml <<'TOML'
[project]
name = "rb2"
sdk_version = "0.10.0"
game_root = "game"
[entrypoint]
file_path = "game/default.xex"
out_directory_path = "generated/default"
includes = ["functions.toml"]
TOML
"$generator" --force codegen rb2_manifest.toml > codegen.log 2>&1 || { tail -40 codegen.log; exit 1; }
tail -12 codegen.log