#ifndef PGLITE_NATIVE_H
#define PGLITE_NATIVE_H

#include <stdio.h>

#ifndef EMSCRIPTEN_KEEPALIVE
#define EMSCRIPTEN_KEEPALIVE
#endif

#ifdef __cplusplus
extern "C" {
#endif

int EMSCRIPTEN_KEEPALIVE pgl_native_startup(const char *prefix, const char *dbname);
int EMSCRIPTEN_KEEPALIVE pgl_native_initdb_if_needed(void);
int EMSCRIPTEN_KEEPALIVE pgl_native_start_backend(const char *dbname);
int EMSCRIPTEN_KEEPALIVE pgl_run_sql_stream(FILE *stream, const char *dbname, const char *username);
int EMSCRIPTEN_KEEPALIVE pgl_run_sql_file(const char *path, const char *dbname, const char *username);
int EMSCRIPTEN_KEEPALIVE pgl_native_run_sql_file(const char *path, const char *dbname, const char *username);

#ifdef __cplusplus
}
#endif

#endif /* PGLITE_NATIVE_H */

