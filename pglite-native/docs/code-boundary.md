# Native Code Boundary (PG Upstream vs Pglite)

This document defines which code is PostgreSQL upstream and which code is
owned by pglite native work.

## Scope

Primary focus: native embedding (`libpglite.so`) in this repo.

## Baseline

Classification baseline:

- Upstream branch: `upstream/REL_16_STABLE`
- Pglite base branch: `origin/pglite/REL_16_STABLE`

Rule:

- If a path exists in `upstream/REL_16_STABLE`, it is PG upstream code.
- If a path does not exist in `upstream/REL_16_STABLE`, it is pglite-added
  code.

## 1) Pglite-Owned (Native) Code

These are not from PG upstream; they are native embedding code we own.

- `pglite-native/`
- `native-tests/`
- `native-example/`
- `pglite/includes/pglite.h`
- `pglite/includes/pglite-native.h`
- `pglite/includes/pglite-comm.h`
- `src/backend/utils/pglite_proto_hook.c`
- `src/include/pglite/result_hook.h`
- `src/include/port/wasm_common.h`

## 2) PG Upstream Code (Patched by Us for Native Path)

These files are originally PG upstream files; native behavior is introduced
through limited patch points.

- `src/backend/access/common/printtup.c`
- `src/backend/storage/ipc/ipc.c`
- `src/backend/utils/error/elog.c`
- `src/bin/initdb/initdb.c`
- `src/include/storage/ipc.h`
- `src/include/storage/dsm_impl.h`

## 3) PG Upstream Code (Use As-Is)

Most files under `src/` remain PG code and should be treated as upstream
implementation, not native-owned modules.

## Practical Boundary For Reorganization

When reorganizing, keep this contract:

- Put native product logic in `pglite-native/`.
- Keep public API in `pglite/includes/`.
- Keep PG patch surface in `src/` as small as possible.
- New PG integration hooks should prefer:
  - `src/backend/utils/pglite_*.c`
  - `src/include/pglite/*.h`

## Audit Commands

Use these commands to verify ownership quickly:

```bash
# 1) Compare pglite fork against PG upstream
git diff --name-status upstream/REL_16_STABLE...origin/pglite/REL_16_STABLE

# 2) Check whether a file exists in PG upstream
f="src/backend/storage/ipc/ipc.c"
git cat-file -e "upstream/REL_16_STABLE:$f" && echo "PG upstream"

# 3) Native focus paths and whether they are upstream or ours
git ls-files pglite-native native-tests native-example pglite/includes \
  src/include/pglite src/backend/utils/pglite_proto_hook.c \
  src/backend/access/common/printtup.c src/backend/storage/ipc/ipc.c \
  src/backend/utils/error/elog.c src/bin/initdb/initdb.c \
  src/include/storage/ipc.h src/include/storage/dsm_impl.h \
  src/include/port/wasm_common.h \
| while read -r f; do
    if git cat-file -e "upstream/REL_16_STABLE:$f" 2>/dev/null; then
      echo "UPSTREAM  $f"
    else
      echo "OURS      $f"
    fi
  done
```
