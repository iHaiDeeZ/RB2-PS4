#!/usr/bin/env bash
set -euo pipefail
root=$(cd "$(dirname "$0")/.." && pwd)
work=${RB2_WORK:-$HOME/rb2-build}
gow=${GOW2_WORK:-$HOME/gow2-build}
source "${PS4_KIT:-$HOME/ps4-kit}/toolchain/env.sh"
gen=$work/codegen/generated/default
cd "$work/codegen"
python3 "$gow/src/gow2/tools/patch_switch_traps.py" "$gen/*.cpp"
if grep -q '^#if REX_PLATFORM_WIN32 || (REX_PLATFORM_MAC && REX_ARCH_ARM64)' "$gen/rb2_pch.h"; then
    sed -i '/^#if REX_PLATFORM_WIN32 || (REX_PLATFORM_MAC && REX_ARCH_ARM64)/s/REX_PLATFORM_WIN32/REX_PLATFORM_WIN32 || REX_PLATFORM_PS4/' "$gen/rb2_pch.h"
fi
grep -q '^#if REX_PLATFORM_WIN32 || REX_PLATFORM_PS4 || (REX_PLATFORM_MAC && REX_ARCH_ARM64)' "$gen/rb2_pch.h"
# The SDK puts its output archives in its source tree. Isolate the RB2
# presenter build so other games keep their original SDK binaries.
sdk="$work/sdk"
mkdir -p "$sdk"
rsync -a --exclude=/out --exclude=/.git --link-dest="$gow/src/sdk" "$gow/src/sdk/" "$sdk/"
ps4_cmake -S "$root/ps4" -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PROJECT_rb2_INCLUDE="$PS4_KIT/ps4-kit.cmake" -DPS4_KIT_NETFS=OFF \
  -DGOW2_PS4_DIR="$gow/src/gow2/ps4" -DREXSDK_DIR="$sdk" -DRB2_GENERATED="$gen" -DREXGLUE_PLATFORM_PS4=ON \
  -DREXGLUE_BUILD_HOST_TOOLS=OFF -DREXGLUE_USE_VULKAN=ON -DREXGLUE_ENABLE_TRACY=OFF -DREXGLUE_BUILD_TESTS=OFF
ninja -C "$work/build" -j"${RB2_JOBS:-8}" rb2_eboot
