#!/bin/bash
#
# build.sh — One-shot build & test for pglite-native (libpglite.so)
#
# Usage:
#   ./build.sh              # build + test (release)
#   ./build.sh build        # build only
#   ./build.sh test         # test only (requires prior build)
#   ./build.sh clean        # remove build artifacts
#   DEBUG=true ./build.sh   # debug build + test
#
# Environment variables:
#   DEBUG=true           — debug build (adds -gsource-map, no optimisation)
#   JOBS=N               — parallelism for make (default: nproc)
#   INSTALL_PREFIX       — path to dependency libs (libxml2, libxslt, …)
#   SKIP_TESTS=true      — skip the test phase even in the default mode
#   SKIP_CONFIGURE=true  — force-skip ./configure even if it would normally run
#   FORCE_CONFIGURE=true — force re-run ./configure even if config.status exists
#

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR"

# ── tunables ────────────────────────────────────────────────────────────
DIST_DIR="$SCRIPT_DIR/dist"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"
PGLITE_BASE_CFLAGS="-D__PGLITE__ -DPGLITE_NATIVE_BUILD"

if [ "${DEBUG:-}" = true ]; then
    PGLITE_CFLAGS="$PGLITE_BASE_CFLAGS -g -gsource-map --no-wasm-opt"
else
    PGLITE_CFLAGS="$PGLITE_BASE_CFLAGS -g"
    unset DEBUG 2>/dev/null || true
fi

# ── colours (no-op when stdout is not a terminal) ──────────────────────
if [ -t 1 ]; then
    BOLD='\033[1m'  GREEN='\033[32m'  RED='\033[31m'
    YELLOW='\033[33m'  CYAN='\033[36m'  RESET='\033[0m'
else
    BOLD='' GREEN='' RED='' YELLOW='' CYAN='' RESET=''
fi

info()  { echo -e "${BOLD}${CYAN}[INFO]${RESET}  $*"; }
ok()    { echo -e "${BOLD}${GREEN}[OK]${RESET}    $*"; }
warn()  { echo -e "${BOLD}${YELLOW}[WARN]${RESET}  $*"; }
fail()  { echo -e "${BOLD}${RED}[FAIL]${RESET}  $*"; }
step()  { echo -e "\n${BOLD}── $* ──${RESET}"; }

die() { fail "$@"; exit 1; }

timer_start() { _T_START=$(date +%s); }
timer_show()  {
    local elapsed=$(( $(date +%s) - _T_START ))
    local m=$(( elapsed / 60 ))  s=$(( elapsed % 60 ))
    echo -e "  ${CYAN}elapsed: ${m}m${s}s${RESET}"
}

# ── step functions ─────────────────────────────────────────────────────

do_configure() {
    step "Step 1/5: configure"
    timer_start

    local CONFIG_STATUS="config.status"
    local RUN_CONFIGURE=false

    if [ "${SKIP_CONFIGURE:-}" = true ]; then
        warn "SKIP_CONFIGURE=true — skipping"
        return 0
    fi

    if [ ! -f "$CONFIG_STATUS" ]; then
        info "config.status missing — running ./configure"
        RUN_CONFIGURE=true
    elif [ "${FORCE_CONFIGURE:-}" = true ]; then
        info "FORCE_CONFIGURE=true — re-running ./configure"
        RUN_CONFIGURE=true
    else
        # Reconfigure if prefix drifted (e.g. old /install/pglite build cache)
        local CONFIGURED_PREFIX
        CONFIGURED_PREFIX="$(grep '^S\["prefix"\]=' "$CONFIG_STATUS" 2>/dev/null \
            | sed 's/^S\["prefix"\]="//;s/"$//')"

        if [ -n "$CONFIGURED_PREFIX" ] && [ "$CONFIGURED_PREFIX" != "$DIST_DIR" ]; then
            info "prefix mismatch ($CONFIGURED_PREFIX != $DIST_DIR) — re-running ./configure"
            RUN_CONFIGURE=true
        else
            info "config.status is up-to-date — skipping ./configure"
        fi
    fi

    if [ "$RUN_CONFIGURE" = true ]; then
        # Default to e2fs/libuuid for Linux builds; allow override.
        local UUID_TYPE="${PGLITE_UUID_TYPE:-e2fs}"

        # Auto-detect library path
        local LIBDIR="${INSTALL_PREFIX:-/usr}/lib"
        if [ -d "/usr/lib/x86_64-linux-gnu" ] && [ -z "${INSTALL_PREFIX:-}" ]; then
            LIBDIR="/usr/lib/x86_64-linux-gnu"
        fi

        info "uuid=$UUID_TYPE  libdir=$LIBDIR"

        LDFLAGS_SL="-shared" \
        CFLAGS="${PGLITE_CFLAGS} -fPIC -Wno-declaration-after-statement -Wno-macro-redefined -Wno-unused-function -Wno-missing-prototypes -Wno-incompatible-pointer-types" \
        ./configure \
            --disable-spinlocks --disable-largefile \
            --without-llvm --without-pam --with-openssl=no \
            --without-readline --without-icu \
            --with-includes="${INSTALL_PREFIX:-/usr}/include:${INSTALL_PREFIX:-/usr}/include/libxml2:$(pwd)/pglite/includes" \
            --with-libraries="$LIBDIR" \
            --with-uuid="$UUID_TYPE" --with-zlib --with-libxml --with-libxslt \
            --with-template=emscripten \
            --prefix="$DIST_DIR" \
        || die "configure failed"

        info "cleaning stale objects to avoid non-PIC link artifacts"
        make -C src/backend clean >/dev/null 2>&1 || true
        make -C src/common clean >/dev/null 2>&1 || true
        make -C src/port clean >/dev/null 2>&1 || true
        make -C src/timezone clean >/dev/null 2>&1 || true
    fi

    timer_show
}

do_headers() {
    step "Step 2/5: generate headers & clean stale symlinks"
    timer_start

    rm -f src/include/utils/header-stamp \
          src/include/nodes/header-stamp \
          src/include/storage/header-stamp
    find src/include -type l ! -exec test -e {} \; -delete 2>/dev/null || true

    make -C src/backend generated-headers \
        || die "header generation failed"

    ok "headers generated"
    timer_show
}

do_backend() {
    step "Step 3/5: compile & install PostgreSQL core"
    timer_start

    # ── compile ────────────────────────────────────────────────────────
    # The top-level `make` also builds src/bin (pg_waldump etc.) which may
    # have link errors irrelevant to pglite.  Build only the components we
    # actually need for the .so.
    local COMPONENTS=(
        "src/common"
        "src/port"
        "src/timezone"
        "src/backend/utils/mb/conversion_procs"
        "src/backend/snowball"
        "src/include"
        "src/interfaces"
        "src/backend/replication/libpqwalreceiver"
        "src/backend/replication/pgoutput"
    )

    for comp in "${COMPONENTS[@]}"; do
        PGLITE_BUILD_MODE=so make PORTNAME=emscripten -j"$JOBS" -C "$comp" all 2>&1 \
            || die "compile failed in $comp"
    done

    # Build backend static archives needed by libpglite.so without linking
    # the standalone postgres executable (which is not required here).
    PGLITE_BUILD_MODE=so make PORTNAME=emscripten -j"$JOBS" -C src/backend postgres-pglite 2>&1 \
        || die "compile failed in src/backend (postgres-pglite)"

    ok "compilation finished"

    # ── install ────────────────────────────────────────────────────────
    for comp in "${COMPONENTS[@]}"; do
        PGLITE_BUILD_MODE=so make PORTNAME=emscripten -C "$comp" install 2>&1 \
            || die "install failed in $comp"
    done

    ok "install finished  ->  $DIST_DIR/"
    timer_show
}

do_pglite_so() {
    step "Step 4/5: build libpglite.so"
    timer_start

    local PGLITE_EMSCRIPTEN_FLAGS="-shared -o pglite.so"
    PGLITE_BUILD_MODE=so \
    PGLITE_CFLAGS="$PGLITE_CFLAGS $PGLITE_EMSCRIPTEN_FLAGS" \
    make PORTNAME=emscripten -j"$JOBS" -C src/backend/ install-pglite \
        || die "pglite.so build failed"

    # The Makefile installs to the --prefix from ./configure which may be
    # dist-user/ (the original default).  Create a dist -> <actual> symlink
    # so that native-tests/Makefile and users can always use ./dist/.
    local ACTUAL_PREFIX
    ACTUAL_PREFIX="$(grep '^S\["prefix"\]' config.status 2>/dev/null \
        | sed 's/^S\["prefix"\]="//;s/"$//' || echo "$DIST_DIR")"

    if [ -n "$ACTUAL_PREFIX" ] && [ "$ACTUAL_PREFIX" != "$DIST_DIR" ] \
       && [ -f "$ACTUAL_PREFIX/lib/pglite.so" ]; then
        rm -f "$DIST_DIR"
        ln -sfn "$ACTUAL_PREFIX" "$DIST_DIR"
        info "symlinked dist -> $(basename "$ACTUAL_PREFIX")"
    fi

    if [ -f "$DIST_DIR/lib/pglite.so" ]; then
        ok "pglite.so installed  ->  $DIST_DIR/lib/pglite.so"
        ls -lh "$DIST_DIR/lib/pglite.so"
    else
        die "pglite.so not found at $DIST_DIR/lib/pglite.so"
    fi

    timer_show
}

do_test() {
    step "Step 5/5: native tests"
    timer_start

    if [ ! -d native-tests ]; then
        warn "native-tests/ directory not found — skipping tests"
        return 0
    fi

    info "ensuring runtime files (bin/share) for initdb-driven tests..."
    PGLITE_BUILD_MODE=so make PORTNAME=emscripten -C src/backend install \
        || die "runtime install failed in src/backend"
    PGLITE_BUILD_MODE=so make PORTNAME=emscripten -C src/bin/initdb install \
        || die "runtime install failed in src/bin/initdb"

    info "building test binaries..."
    make -C native-tests clean 2>/dev/null || true
    make -C native-tests PGLITE_DIST_DIR="$DIST_DIR" all \
        || die "test compilation failed"

    info "running tests..."
    local PASSED=0  FAILED=0  TOTAL=0
    local TEST_BINS
    TEST_BINS="$(cd native-tests && ls t_*.c 2>/dev/null | sed 's/\.c$//' | sort)"

    if [ -z "$TEST_BINS" ]; then
        die "no test sources (t_*.c) found in native-tests/"
    fi

    for t in $TEST_BINS; do
        TOTAL=$((TOTAL + 1))
        printf "  %-35s" "$t"
        if PGLITE_NATIVE_DIST="$DIST_DIR" "./native-tests/$t" > /tmp/pglite-test-$t.log 2>&1; then
            echo -e "${GREEN}PASS${RESET}"
            PASSED=$((PASSED + 1))
        else
            echo -e "${RED}FAIL${RESET}"
            FAILED=$((FAILED + 1))
            echo "    log: /tmp/pglite-test-$t.log"
        fi
    done

    echo ""
    if [ "$FAILED" -eq 0 ]; then
        ok "all $TOTAL tests passed"
    else
        fail "$FAILED/$TOTAL tests failed"
    fi

    timer_show
    [ "$FAILED" -eq 0 ] || return 1
}

do_clean() {
    step "Cleaning build artifacts"
    make -C native-tests clean 2>/dev/null || true
    rm -rf "$DIST_DIR"
    # Also remove the old dist-user symlink/directory if it exists
    rm -rf dist-user
    ok "clean done"
}

# ── main entry point ───────────────────────────────────────────────────

main() {
    local cmd="${1:-all}"

    echo ""
    echo -e "${BOLD}pglite-native build system${RESET}"
    echo -e "  mode:  ${DEBUG:+debug}${DEBUG:-release}"
    echo -e "  jobs:  $JOBS"
    echo -e "  dist:  $DIST_DIR"
    echo ""

    case "$cmd" in
        all)
            do_configure
            do_headers
            do_backend
            do_pglite_so
            if [ "${SKIP_TESTS:-}" != true ]; then
                do_test
            else
                warn "SKIP_TESTS=true — skipping test phase"
            fi
            echo ""
            ok "build complete"
            ;;
        build)
            do_configure
            do_headers
            do_backend
            do_pglite_so
            echo ""
            ok "build complete (tests skipped)"
            ;;
        test)
            if [ ! -f "$DIST_DIR/lib/pglite.so" ]; then
                die "pglite.so not found — run './build.sh build' first"
            fi
            do_test
            ;;
        clean)
            do_clean
            ;;
        *)
            echo "Usage: $0 [all|build|test|clean]"
            echo ""
            echo "  all    — full build + test (default)"
            echo "  build  — build only, no tests"
            echo "  test   — run tests (requires prior build)"
            echo "  clean  — remove build artifacts"
            echo ""
            echo "Environment variables:"
            echo "  DEBUG=true           debug build"
            echo "  JOBS=N               parallelism (default: nproc)"
            echo "  SKIP_TESTS=true      skip tests in 'all' mode"
            echo "  SKIP_CONFIGURE=true  force-skip ./configure"
            echo "  FORCE_CONFIGURE=true force re-run ./configure"
            exit 1
            ;;
    esac
}

main "$@"
