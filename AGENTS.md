# AGENTS.md

This document contains guidelines for agentic coding tools working on this PostgreSQL PGLite codebase.

## Build, Lint, and Test Commands

### Building PGLite
```bash
# Configure the project (run if config.status doesn't exist or is stale)
./configure --host aarch64-unknown-linux-gnu --disable-spinlocks \
  --disable-largefile --without-llvm --without-pam --with-openssl=no \
  --without-readline --without-icu --with-includes=$INSTALL_PREFIX/include \
  --with-libraries=$INSTALL_PREFIX/lib --with-uuid=ossp --with-zlib \
  --with-libxml --with-libxslt --with-template=emscripten

# Build the project
make -j

# Build PGLite specifically
make -C src/backend postgres-pglite

# Build native libpglite.so
PGLITE_BUILD_MODE=so make -j
```

### Building WASM PGLite
```bash
./build-pglite.sh
```

### Building Native PGLite
```bash
./build-libpglite.sh
```

### Testing
```bash
# Run regression tests
make -C src/test/regress check

# Run single regression test
cd src/test/regress && ./runtest single <testname>

# Run all standard tests
make check

# Run specific test module
make -C src/test/modules/<module_name> check

# Run installation check tests
make installcheck

# Native pglite example test
cd native-example && make && ./test_sql_minimal
```

**Note:** Tests are automatically skipped when PORTNAME=emscripten (see src/test/Makefile)

## Code Style Guidelines

### File Organization
- Backend C files start with `#include "postgres.h"` first
- Frontend C files start with `#include "postgres_fe.h"`
- Standard system headers follow postgres.h/postgres_fe.h
- Use relative paths for local includes (e.g., `#include "lib/stringinfo.h"`)
- Keep include order: postgres.h -> system headers -> local headers

### Indentation and Formatting
- **Use tabs for indentation** (4 spaces per tab width)
- Line width: 78 characters (fill-column)
- C files use BSD-style formatting
- Use spaces for alignment within lines

### Naming Conventions
- **Functions**: `module_action()` or `ModuleAction()` - e.g., `CheckDims()`, `heap_form_tuple()`
- **Types**: `TypeName` with typedef - e.g., `Vector`, `pglite_db_internal`
- **Macros**: `UPPER_CASE` - e.g., `STATE_DIMS`, `CreateStateDatums`
- **Variables**: `snake_case` - e.g., `column_count`, `row_capacity`
- **Constants**: `UPPER_CASE` or `kConstant` - e.g., `PATH_MAX`
- **File names**: `snake_case.c` / `snake_case.h`

### Error Handling
- Use PostgreSQL's `ereport()` for errors with error codes:
  ```c
  ereport(ERROR,
          (errcode(ERRCODE_DATA_EXCEPTION),
           errmsg("different vector dimensions %d and %d", a->dim, b->dim)));
  ```
- Use `elog()` for simpler logging without error codes
- Wrap operations in `PG_TRY(); ... PG_CATCH(); ... PG_END_TRY();` blocks
- Use `sigsetjmp`/`siglongjmp` for exception handling (see pglite-native/pgl_sjlj.c)

### Memory Management
- Always use PostgreSQL's memory contexts: `palloc()`, `palloc0()`, `pfree()`
- Never use standard malloc/free directly in backend code
- Create dedicated memory contexts for subsystems
- Clean up memory contexts explicitly: `MemoryContextDelete()`
- Use MemoryContextSwitchTo() to change active context

### Type Safety
- Include proper headers: `postgres.h` includes `pg_config.h`, `c.h`, etc.
- Use PostgreSQL-specific types: `int32`, `int64`, `bool`, `Oid`, `Datum`
- Use `Assert()` for debug-time checks (removed in release builds)
- Cast explicitly when needed: `(int32)variable`

### Comments
- Use `/* */` for multi-line comments
- Use `//` sparingly (C99 support is available)
- Add function header comments describing purpose, parameters, return values
- Add module-level comments at top of files describing purpose
- Keep comments concise and relevant

### PostgreSQL-Specific Patterns
- Function declarations need prototypes (check `-Wmissing-prototypes`)
- Use `PG_MODULE_MAGIC;` in extension modules
- Mark exported symbols with appropriate visibility attributes
- Use `__attribute__((visibility("default")))` for pglite API exports
- Define macros before using in code
- Use `#if PG_VERSION_NUM >= 160000` for version-specific code

### PGLite-Specific Guidelines
- Check for `__PGLITE__` or `PGLITE_NATIVE_BUILD` defines
- Use `PGDLLIMPORT` for cross-platform imports
- Handle both WASM and native builds with preprocessor conditionals
- Keep the C API clean and simple (see pglite/includes/pglite.h)
- Use protocol hooks for result interception when needed
- Maintain single-user mode semantics for embedded operation

### Common Pitfalls to Avoid
- Don't mix malloc/free with palloc/pfree
- Don't ignore ereport() warnings
- Don't forget to check for NULL after palloc()
- Don't use variable-length arrays (disabled via -Werror=vla)
- Don't declare functions after statements (disabled via -Wno-declaration-after-statement)
- Don't assume specific integer sizes without int32/int64 types

### File Header Template
```c
/*-------------------------------------------------------------------------
 *
 * filename.c
 *	  Brief description of what this file does
 *
 * More detailed explanation...
 *
 * Portions Copyright (c) 1996-2024, PostgreSQL Global Development Group
 * Portions Copyright (c) 1994, Regents of the University of California
 *
 * IDENTIFICATION
 *	  src/path/to/filename.c
 *
 *-------------------------------------------------------------------------
 */
```

### Extension Development
- Extension code goes in `contrib/` or `pglite/` directories
- Use `PG_MODULE_MAGIC;` at top of extension source
- Implement `_PG_init()` for initialization
- Follow PGXS conventions for Makefiles
- Provide SQL control files with .sql extension
- Include expected output files for tests in expected/

### Testing Guidelines
- Write regression tests in SQL format
- Place test files in appropriate test directories
- Include expected output matching SQL test results
- Test both success and error paths
- Clean up test data after completion
