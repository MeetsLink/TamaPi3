#!/usr/bin/env bash
source "$(dirname "$0")/env.sh"
cd "$(dirname "$0")/../../.."
# This reference CPU discovers code and measures execution counts in the
# browser only. It is not part of the Xtensa module.
emcc -std=c17 -O3 -Wno-attributes -DTP_RECORD_CODE_RAM=1 -Iinclude -Ithird_party/paramix/core \
  runtime/device.c runtime/native_bus.c runtime/native_wait.c runtime/pcm.c runtime/reference.c \
  runtime/flash_seed.c tools/reference_runner.c tools/discovery_entry.c \
  $ldflags -o "$work/out/trace.mjs"
