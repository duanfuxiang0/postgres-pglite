#!/bin/bash

### NOTES ###
# $INSTALL_PREFIX is expected to point to the installation folder of various libraries needed by libpglite (see libpglite-builder)
#############

# final output folder
INSTALL_FOLDER=${INSTALL_FOLDER:-"/install/pglite"}

PGLITE_BASE_CFLAGS="-D__PGLITE__ -DPGLITE_NATIVE_BUILD"

# build with optimizations by default aka release (keep debug symbols)
PGLITE_CFLAGS="$PGLITE_BASE_CFLAGS -g"
if [ "$DEBUG" = true ]
then
    echo "pglite: building debug version."
    PGLITE_CFLAGS="$PGLITE_BASE_CFLAGS -g -gsource-map --no-wasm-opt"
else
    echo "pglite: building release version."
    # we shouldn't need to do this, but there's a bug somewhere that prevents a successful build if this is set
    unset DEBUG
fi

echo "pglite: PGLITE_CFLAGS=$PGLITE_CFLAGS"

# run ./configure only if config.status is older than this file
# TODO: we should ALSO check if any of the PGLITE_CFLAGS have changed and trigger a ./configure if they did!!!
REF_FILE="build-libpglite.sh"
CONFIG_STATUS="config.status"
RUN_CONFIGURE=false

if [ ! -f "$CONFIG_STATUS" ]; then
    echo "$CONFIG_STATUS does not exist, need to run ./configure"
    RUN_CONFIGURE=true
elif [ "$REF_FILE" -nt "$CONFIG_STATUS" ]; then
    echo "$CONFIG_STATUS is older than $REF_FILE. Need to run ./configure."
    RUN_CONFIGURE=true
else
    echo "$CONFIG_STATUS exists and is newer than $REF_FILE. ./configure will NOT be run."
fi

# Step 1: configure the project
if [ "$RUN_CONFIGURE" = true ]; then
    LDFLAGS_SL="-shared" \
    CFLAGS="${PGLITE_CFLAGS} -fpic -Wno-declaration-after-statement -Wno-macro-redefined -Wno-unused-function -Wno-missing-prototypes -Wno-incompatible-pointer-types" ./configure --disable-spinlocks --disable-largefile --without-llvm --without-pam --with-openssl=no --without-readline --without-icu --with-includes=$INSTALL_PREFIX/include:$INSTALL_PREFIX/include/libxml2:$(pwd)/pglite/includes --with-libraries=$INSTALL_PREFIX/lib --with-uuid=ossp --with-zlib --with-libxml --with-libxslt --with-template=emscripten --prefix=$INSTALL_FOLDER || { echo 'error: emconfigure failed' ; exit 11; }
else
    echo "Warning: configure has not been run because RUN_CONFIGURE=${RUN_CONFIGURE}"
fi

# Step 2: Clean up broken symlinks and stamps from previous builds
echo "pglite: Cleaning up broken symlinks and header stamps..."
rm -f src/include/utils/header-stamp src/include/nodes/header-stamp src/include/storage/header-stamp
find src/include -type l ! -exec test -e {} \; -delete 2>/dev/null || true

# Step 3: Generate required headers first
echo "pglite: Generating required headers..."
make -C src/backend generated-headers || { echo 'error: failed to generate headers' ; exit 20; }

# Step 4: make and install all except pglite
PGLITE_BUILD_MODE=so make PORTNAME=emscripten -j || { echo 'error: make PORTNAME=emscripten -j' ; exit 21; }
PGLITE_BUILD_MODE=so make PORTNAME=emscripten install || { echo 'error: make PORTNAME=emscripten install' ; exit 22; }

# NOTE: For the native libpglite.so build we do not need contrib or extra
# pglite extensions tarballs, and they pull in extra toolchain requirements
# (xml2-config, pg_config, LLVM_NM, etc.).  We therefore skip Steps 3 and 4
# from the WASM build pipeline here and go straight to building the core .so.

# Step 5: make and install libpglite.so
PGROOT="${INSTALL_FOLDER}"

PGLITE_EMSCRIPTEN_FLAGS="-shared -o pglite.so"
PGLITE_BUILD_MODE=so PGLITE_CFLAGS="$PGLITE_CFLAGS $PGLITE_EMSCRIPTEN_FLAGS" make PORTNAME=emscripten -j -C src/backend/ install-pglite || { echo 'make OPTFLAGS="" PORTNAME=emscripten -j -C pglite' ; exit 51; }
