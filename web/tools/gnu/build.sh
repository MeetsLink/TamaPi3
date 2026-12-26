#!/usr/bin/env bash
# Developer build only. Use a native Linux filesystem for the compiler tree.
set -euo pipefail
tools=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$tools/../../.." && pwd)
cache=${TP_GNU_WORK:-"$HOME/.cache/tamapi3/web-wasm"}
output=${TAMAPI_WASM:-"$repo/build/wasm"}
mkdir -p "$cache" "$output"
output=$(cd "$output" && pwd)
cd "$cache"
fetch(){
  local name=$1 url=$2 digest=$3 path=$4
  if ! test -f "$name"; then curl --retry 3 --fail --location --max-time 600 "$url" -o "$name.part"; mv "$name.part" "$name"; fi
  echo "$digest  $name" | sha256sum --check -
  if ! test -d "$path"; then tar xf "$name"; fi
}
fetch gcc.tgz https://codeload.github.com/espressif/gcc/tar.gz/refs/tags/esp-14.2.0_20250730 c31e9204d06aebf50c0d33a6283eaacb94837017f6e7fdca1761b508e545f5f0 gcc-esp-14.2.0_20250730
fetch binutils.tgz https://codeload.github.com/espressif/binutils-gdb/tar.gz/refs/tags/esp-2.43.1_20250730 dacb749672055cb27bb154298a30d6d6fb30e8ae1ed021105c905abdb88a8996 binutils-gdb-esp-2.43.1_20250730
fetch xt.tar.gz https://codeload.github.com/espressif/xtensa-overlays/tar.gz/ef3bd5ed567e363e714d32402e73f2be99f03cfe 99ed1b3a8bc8d517f781c10414045ffa1aadc7f83201e324d864a930e9ccbed2 xtensa-overlays-ef3bd5ed567e363e714d32402e73f2be99f03cfe
fetch gmpsrc.tar.xz https://mirrors.kernel.org/gnu/gmp/gmp-6.3.0.tar.xz a3c2b80201b89e68616f4ad30bc66aee4927c3ce50e33929ca819d5c43538898 gmp-6.3.0
fetch mpfr-4.2.1.tar.xz https://mirrors.kernel.org/gnu/mpfr/mpfr-4.2.1.tar.xz 277807353a6726978996945af13e52829e3abd7a9a5b7fb2793894e18f1fcbb2 mpfr-4.2.1
fetch mpc-1.3.1.tar.gz https://gcc.gnu.org/pub/gcc/infrastructure/mpc-1.3.1.tar.gz ab642492f5cf882b74aa0cb730cd410a81edcdbec895183ce930e706c1c759b8 mpc-1.3.1
if ! test -f emsdk/upstream/emscripten/emscripten-version.txt || ! grep -Fxq '"4.0.23"' emsdk/upstream/emscripten/emscripten-version.txt; then
  if ! test -d emsdk; then
    git clone --no-checkout https://github.com/emscripten-core/emsdk.git
    git -C emsdk checkout --detach 99c1928d46a29232be300eb18ebe8b3a8069b414
  fi
  (cd emsdk && ./emsdk install 4.0.23 && ./emsdk activate 4.0.23)
fi
for name in math binutils gcc trace boot;do bash "$tools/$name.sh";done
cc=${TAMAPI_XTENSA_CC:-$(python3 -c 'import json,os;print(json.load(open(os.path.expanduser("~/.cache/tamapi3/environment.json")))["compiler"])')}
"$cc" --version | grep 'esp-14.2.0_20250730'
python3 "$tools/sysroot.py" "$cc" out/sysroot.zip
mkdir -p out/licenses
cp gcc-esp-14.2.0_20250730/COPYING.RUNTIME out/licenses/GCC-Runtime.txt
cp gcc-esp-14.2.0_20250730/COPYING3.LIB out/licenses/LGPL-3.0.txt
cp emsdk/upstream/emscripten/LICENSE out/licenses/Emscripten.txt
cp emsdk/upstream/emscripten/AUTHORS out/licenses/Emscripten-Authors.txt
cp -r out/licenses "$output/"
cp out/{*.wasm,*.mjs,sysroot.zip} "$output/"
