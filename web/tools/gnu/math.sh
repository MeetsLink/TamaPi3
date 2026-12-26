#!/usr/bin/env bash
source "$(dirname "$0")/env.sh"
for package in gmp-6.3.0 mpfr-4.2.1 mpc-1.3.1; do
  name=${package%%-*}
  test -f "$DEPS/lib/lib$name.a" && continue
  case "$name" in
    gmp) opts="--disable-assembly CC_FOR_BUILD=gcc";;
    mpfr) opts="--with-gmp=$DEPS";;
    mpc) opts="--with-gmp=$DEPS --with-mpfr=$DEPS";;
  esac
  mkdir -p "build-$name"
  (cd "build-$name"
   emconfigure "$work/$package/configure" --build="$BUILD" --host=wasm32 --prefix="$DEPS" --disable-shared --enable-static $opts
   emmake make -j12 MAKEINFO=true
   emmake make install MAKEINFO=true)
done
