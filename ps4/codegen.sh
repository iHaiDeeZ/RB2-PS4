#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
work=${RB2_WORK:-$HOME/rb2-build}
game=${RB2_GAME:-"$root/../Dragon Ball - Raging Blast 2 (USA)"}
generator=${REXGLUE:-$HOME/vig8-build/src/rexglue-host/out/linux-amd64/rexglue}
mkdir -p "$work/codegen/game"
cd "$work/codegen"
echo "d0291e647c33a5837a5d3521198ecb67a4e8d9bee80bbf691254a234e3ee989c  $game/default.xex" | sha256sum -c -
cp "$game/default.xex" game/default.xex
sed -n '/^\[functions\]/,$p' "$root/rb2_config.toml" > functions.toml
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