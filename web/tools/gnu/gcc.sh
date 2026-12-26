#!/usr/bin/env bash
source "$(dirname "$0")/env.sh"
src="$work/gcc-esp-14.2.0_20250730"
mkdir -p build-gcc && cd build-gcc
if ! test -f Makefile; then
  cp "$work"/xtensa-overlays-*/xtensa_esp32s3/gcc/include/xtensa-config.h "$src/include/"
  # Cross configure cannot execute the JS assembler/loader probes.
  # The bundled Xtensa GNU tools support .hidden and mergeable sections.
  export gcc_cv_as_hidden=yes gcc_cv_ld_hidden=yes gcc_cv_as_shf_merge=yes
  # The native driver detects GNU ld's plugin by executing it. In the
  # browser the plugin protocol is implemented by src/lto.js. Enable slim
  # IR objects so cc1 does not also generate unused non-LTO machine code.
  sed -i 's/^gcc_cv_lto_plugin=0$/gcc_cv_lto_plugin=2/' "$src/gcc/configure"
  emconfigure "$src/configure" --build="$BUILD" --host=wasm32 --target="$TARGET" --prefix=/gcc \
    --with-pkgversion="crosstool-NG esp-14.2.0_20250730" --with-newlib --enable-languages=c,lto \
    --with-gmp="$DEPS" --with-mpfr="$DEPS" --with-mpc="$DEPS" --disable-bootstrap \
    --disable-shared --disable-threads --disable-nls --disable-libssp --disable-libada \
    --disable-libquadmath --disable-libgomp --disable-libvtv --disable-libstdcxx --enable-lto \
    --disable-plugin --disable-libcc1 --disable-multilib --without-zstd --without-headers --disable-werror \
    --enable-checking=release --disable-libsanitizer --disable-libatomic --disable-libitm MAKEINFO=true
fi
# GCC 14 performs some required mutations inside gcc_assert (e.g. insertion
# into vi_for_tree). With checking disabled, Clang's GCC compatibility
# version selects a macro that never evaluates these expressions.
cppflags="$flags -fno-strict-aliasing -fno-delete-null-pointer-checks -fwrapv"
emmake make -j9 -Otarget all-gcc TARGET-gcc='cc1 lto1' CFLAGS="$flags" CXXFLAGS="$cppflags" MAKEINFO=true
for feature in ENABLE_ASSERT_CHECKING HAVE_GAS_HIDDEN HAVE_GAS_SHF_MERGE; do
  grep -q "^#define $feature 1" gcc/auto-host.h || {
    echo "GCC cache is missing $feature. Use a fresh TP_GNU_WORK." >&2
    exit 1
  }
done
grep -q '^#define HAVE_LTO_PLUGIN 2' gcc/auto-host.h || {
  echo "GCC is missing slim LTO support. Use a fresh TP_GNU_WORK." >&2
  exit 1
}
for name in cc1 lto1; do
  mv "gcc/$name" "gcc/$name.initial"
  emmake make -j9 -C gcc "$name" CFLAGS="$flags" CXXFLAGS="$cppflags" LDFLAGS="-O1 -sASSERTIONS=0 $ldflags"
  cp "gcc/$name" "$work/out/$name.mjs"
  cp "gcc/$name.wasm" "$work/out/"
done
