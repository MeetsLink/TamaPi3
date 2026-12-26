#!/usr/bin/env bash
source "$(dirname "$0")/env.sh"
src="$work/binutils-gdb-esp-2.43.1_20250730"
mkdir -p build-binutils && cd build-binutils
if ! test -f Makefile; then
  cp "$work"/xtensa-overlays-*/xtensa_esp32s3/binutils/include/xtensa-config.h "$src/include/"
  cp "$work"/xtensa-overlays-*/xtensa_esp32s3/binutils/bfd/xtensa-modules.c "$src/bfd/"
  emconfigure "$src/configure" --build="$BUILD" --target="$TARGET" --host=wasm32 --enable-ld=default \
    --enable-deterministic-archives --disable-doc --disable-gprof --disable-gprofng --disable-nls \
    --disable-gdb --disable-gdbserver --disable-libdecnumber --disable-readline --disable-sim \
    --disable-werror --disable-plugins --without-zstd --disable-shared --disable-gold
fi
emmake make -j10 MAKEINFO=true CFLAGS="$flags" all-gas all-ld all-binutils
for path in gas/as-new ld/ld-new binutils/strip-new; do
  name=${path##*/}
  emmake make -C "${path%/*}" -W "$name.o" CFLAGS="$flags" LDFLAGS="$ldflags" "$name"
  if ! grep -q 'export default' "$path"; then
    touch "${path%/*}/Makefile"
    mv "$path" "$path.initial"
    emmake make -C "${path%/*}" CFLAGS="$flags" LDFLAGS="$ldflags" "$name"
  fi
  cp "$path" "$work/out/$name.mjs"
  cp "$path.wasm" "$work/out/"
done
