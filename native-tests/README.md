# native-tests (pglite native C API)

This directory contains black-box tests for the native `libpglite.so` C API.

## Prereqs

- A built `pglite.so` install tree, typically at `postgres-pglite/dist/`:
  - `dist/lib/pglite.so`
  - `dist/bin/*`
  - `dist/share/*`

The tests create an isolated temp prefix under `/tmp/` and copy `dist/` into it
for each test binary.

## Run

```bash
cd postgres-pglite/native-tests
make test
```

## Contract Tests

Use contract tests (`t_contract_*.c`) to verify RFC alignment points.

```bash
cd postgres-pglite/native-tests
make test-contract
```

These tests can fail while RFC alignment work is still in progress.

## Environment Variables

- `PGLITE_DIST_DIR`: Dist directory used for linking (Makefile) and runtime copy.
- `PGLITE_NATIVE_DIST`: Runtime dist directory (overrides `PGLITE_DIST_DIR`).

Example:

```bash
cd postgres-pglite/native-tests
make test PGLITE_DIST_DIR=../dist
```
