#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
work=${RB2_WORK:-$HOME/rb2-build}
disc=${RB2_GAME:-"$root/../PAL"}
dlc=${RB2_DLC:-"$root/../4E4D0826/00000002"}
tools=${VIG8_TOOLS:-$HOME/vig8-build/proj/scripts}
data="$root/out/PAL/RB2"
artwork="$work/pkg-art"
mkdir -p "$artwork" "$root/out/app"
if [[ ${1:-} == stage ]]; then
    echo "a43d7fa4404041deb82ecabb32a22d639b96dac351d4269114a7bc395e1b8973  $disc/default.xex" | sha256sum -c -
    mkdir -p "$data"
    rsync -a --exclude='/$SystemUpdate/' --link-dest="$(realpath "$disc")" "$disc/" "$data/"
    python3 "$tools/stfs-extract.py" "$disc/nxeart" "$work/art-pal"
    python3 - "$work/art-pal/nxeart" "$artwork" <<'PY'
from pathlib import Path
from PIL import Image, ImageOps
import sys
art, dest = map(Path, sys.argv[1:])
with Image.open(art / "nxeslot.jpg") as slot:
    ImageOps.pad(slot.convert("RGB"), (512, 512), color="black").save(dest / "icon0.png")
with Image.open(art / "nxebg.jpg") as bg:
    bg.convert("RGB").save(dest / "pic1.png")
PY
    if [[ -f "$root/out/cover.png" ]]; then cp "$root/out/cover.png" "$artwork/icon0.png"; fi
    if [[ -d "$dlc" ]]; then
        python3 "$tools/stfs-extract.py" "$dlc" "$work/dlc"
        python3 - "$tools/dlc-layout.py" "$dlc" "$work/dlc" "$data/content" <<'PY'
import importlib.util
import sys
spec = importlib.util.spec_from_file_location("dlc_layout", sys.argv.pop(1))
layout = importlib.util.module_from_spec(spec)
spec.loader.exec_module(layout)
layout.TITLE = 0x4E4D0826
layout.main()
PY
    fi
else
    test -s "$artwork/icon0.png" || { echo "Run package.sh stage first" >&2; exit 1; }
    output="$root/out/app/v00.05"
    if [[ ${1:-} == full ]]; then
        output="$root/out/full/v00.05"
        # Keep the full stage on the data volume so the large disc files can be hard-linked.
        stage=$(mktemp -d "$root/out/.full-stage.XXXXXXXX")
        mkdir "$stage/game"
        rsync -a --exclude='/$SystemUpdate/' --link-dest="$(realpath "$disc")" "$disc/" "$stage/game/"
        echo "a43d7fa4404041deb82ecabb32a22d639b96dac351d4269114a7bc395e1b8973  $stage/game/default.xex" | sha256sum -c -
        if [[ -d "$dlc" ]]; then
            test -d "$data/content" || { echo "Run package.sh stage to prepare the DLC" >&2; exit 1; }
            cp -a "$data/content" "$stage/content"
        fi
    elif [[ -z ${1:-} ]]; then
        stage=$(mktemp -d "$work/app-stage.XXXXXXXX")
    else
        echo "Usage: package.sh [stage|full]" >&2
        exit 2
    fi
    mkdir -p "$output"
    mkdir "$stage/sce_sys"
    cp "$artwork/icon0.png" "$artwork/pic1.png" "$stage/sce_sys/"
    cp "$work/build/rb2_eboot/eboot.bin" "$stage/eboot.bin"
    bash "${PS4_KIT:-$HOME/ps4-kit}/scripts/make-pkg.sh" "$stage" DBRB00002 "Dragon Ball Raging Blast 2" 00.05 RB2 "$output"
fi
