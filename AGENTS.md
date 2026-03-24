# AGENTS.md

This file provides guidance for agentic coding tools working in this
repository.

## Project Snapshot

`postgres-pglite` is a PostgreSQL fork for embedded, single-process use.
Current active work is based on the `pglite/REL_17_9` line.

Main build targets:

- `pglite-native/`: native shared library (`dist/lib/pglite.so`)
- `pglite-wasm/`: WASM/Emscripten build

## Preferred Build Workflow

Use `build.sh` as the primary entrypoint for native development:

```bash
./build.sh          # full build + native tests
./build.sh build    # build only
./build.sh test     # run native tests (requires prior build)
./build.sh clean    # clean dist + native test artifacts
```

Useful environment flags:

```bash
DEBUG=true ./build.sh
JOBS=16 ./build.sh build
SKIP_TESTS=true ./build.sh
FORCE_CONFIGURE=true ./build.sh build
```

## Testing

Primary test path:

```bash
./build.sh test
```

This runs all `native-tests/t_*.c` binaries and writes per-test logs to
`/tmp/pglite-test-<name>.log` on failure.

Manual test execution example:

```bash
PGLITE_NATIVE_DIST="$(pwd)/dist" ./native-tests/t_smoke
```

PostgreSQL regression tests remain useful for core changes:

```bash
make -C src/test/regress check
cd src/test/regress && ./runtest single <testname>
```

## Architecture Notes

Core pglite integration points:

- protocol hooks:
  `src/backend/utils/pglite_proto_hook.c`,
  `src/include/pglite/result_hook.h`
- fatal/exit interception:
  `src/backend/storage/ipc/ipc.c`,
  `src/backend/utils/error/elog.c`
- embedded initdb:
  `src/bin/initdb/initdb.c`

Native composition model:

- `pglite-native/pg_main.c` is a single compilation unit that includes
  PostgreSQL main loop and pglite native files.
- public C API lives in `pglite/includes/pglite.h`.

Current runtime constraints:

- single process / single database prefix
- session identity is locked after first SQL execution
- synchronous execution model
- non-reentrant protocol hook usage

## RFC And Design Docs

Design docs are under `rfcs/`, including:

- `0000-template.md`
- `0001` to `0005` runtime RFC series
- `000x-native-runtime-layout.md`
- `minimal-closed-loop-plan.md`
- `native_shell_rfc.md`

When implementing behavior covered by these docs, update the corresponding
RFC in the same change set.

## Code Style

- use tabs for indentation in C sources (PostgreSQL style)
- backend includes start with `#include "postgres.h"`
- frontend includes start with `#include "postgres_fe.h"`
- include order: PostgreSQL header, system headers, local headers
- use `ereport()`/`elog()` for errors
- use PostgreSQL memory APIs (`palloc`, `pfree`, memory contexts), not
  `malloc`/`free` in backend code
- avoid variable-length arrays

## Working Rules

- do not discard unrelated local changes in a dirty working tree
- avoid destructive git commands unless explicitly requested
- keep modifications localized; prefer pglite-native and hook boundaries
- treat `references/` as read-only
