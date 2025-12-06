#!/bin/bash
set -e

# 获取脚本所在目录的父目录（postgres-pglite 根目录）
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

echo "=== Step 1: Building native library ==="
cd "$ROOT_DIR" && docker run --rm \
  -v "$ROOT_DIR:/workspace" \
  -v "$ROOT_DIR/dist:/install/pglite" \
  -w /workspace \
  -e INSTALL_PREFIX=/install/libs \
  -e INSTALL_FOLDER=/install/pglite \
  libpglite-builder \
  bash -c "./build-libpglite.sh" 2>&1 | tee build_native.log

echo ""
echo "=== Step 2: Building and running native tests ==="
cd "$SCRIPT_DIR" && make

echo ""
echo "--- Running test_sql_minimal (legacy dlopen path) ---"
./test_sql_minimal

echo ""
echo "--- Running test_pglite_capi (new C API demo) ---"
./test_pglite_capi

echo ""
echo "=== Test completed successfully ==="

