#!/usr/bin/env bash
source "$(dirname "$0")/env.sh"
cd "$(dirname "$0")/../../.."
emcc -std=gnu17 -O3 -Wno-attributes -Iinclude -Ithird_party/paramix/core \
  runtime/device.c runtime/native_bus.c runtime/native_wait.c runtime/pcm.c runtime/reference.c \
  runtime/flash_seed.c runtime/session.c runtime/tamago_module.c \
  tools/boot_frame.c tools/discovery_entry.c $ldflags -o "$work/out/boot.mjs"
