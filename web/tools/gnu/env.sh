# Run in a separate working directory with emsdk, math and GNU sources.
set -eo pipefail
export work=$PWD
source "$work/emsdk/emsdk_env.sh" >/dev/null 2>&1
export PATH="$work/host/usr/bin:$PATH"
if test -d "$work/host/usr/share/bison"; then export BISON_PKGDATADIR="$work/host/usr/share/bison"; fi
export CONFIG_SITE="$work/config.site" CC_FOR_BUILD=gcc CXX_FOR_BUILD=g++ HOST_CC=gcc BUILD_CC=gcc
export MAKEINFO=true
printf 'am_cv_ar_has_plugin=no\nam_cv_ranlib_has_plugin=no\n' > "$CONFIG_SITE"
export DEPS="$work/deps"
export BUILD="$(gcc -dumpmachine)"
export TARGET=xtensa-esp-elf
export flags="-ffile-prefix-map=$work=/src -DHAVE_PSIGNAL=1 -DCODY_NETWORKING=0 -DELIDE_CODE -Os -Wno-error -Wno-deprecated-declarations"
export ldflags="-sMODULARIZE=1 -sEXPORT_ES6=1 -sFORCE_FILESYSTEM=1 -sEXPORTED_RUNTIME_METHODS=FS,callMain -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sMAXIMUM_MEMORY=4GB -sSTACK_SIZE=8MB -sENVIRONMENT=worker,node -sINVOKE_RUN=0 -sEXIT_RUNTIME=0"
mkdir -p "$work/out" "$DEPS"
