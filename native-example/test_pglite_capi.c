#define _GNU_SOURCE
#include <dlfcn.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "pglite.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef PGLITE_NATIVE_DIST_DEFAULT
#define PGLITE_NATIVE_DIST_DEFAULT "../dist"
#endif

static const char *
resolve_dist_dir(void)
{
    const char *env = getenv("PGLITE_NATIVE_DIST");
    if (env && *env)
        return env;
    return PGLITE_NATIVE_DIST_DEFAULT;
}

static bool
prepare_prefix(const char *prefix, const char *dist_dir)
{
    char cmd[PATH_MAX * 4];
    char base_dir[PATH_MAX];
    char password_file[PATH_MAX];

    snprintf(base_dir, sizeof(base_dir), "%s/base", prefix);
    snprintf(password_file, sizeof(password_file), "%s/password", prefix);

    int len = snprintf(cmd, sizeof(cmd),
                       "rm -rf \"%s\" && mkdir -p \"%s\" && "
                       "cp -R \"%s/.\" \"%s/\" && echo postgres > \"%s\"",
                       prefix,
                       base_dir,
                       dist_dir,
                       prefix,
                       password_file);
    if (len < 0 || (size_t) len >= sizeof(cmd))
        return false;
    return system(cmd) == 0;
}

static void
print_result(pglite_result result)
{
    int64_t rows = pglite_result_row_count(result);
    int32_t cols = pglite_result_column_count(result);

    printf("rows=%" PRId64 ", cols=%" PRId32 "\n", rows, cols);
    for (int64_t r = 0; r < rows; r++)
    {
        printf("row %" PRId64 ": ", r);
        for (int32_t c = 0; c < cols; c++)
        {
            const char *name = pglite_result_column_name(result, c);
            const char *val = pglite_value_is_null(result, c, r)
                                  ? "NULL"
                                  : pglite_value_text(result, c, r);
            printf("%s=%s", name ? name : "(col)", val ? val : "NULL");
            if (c + 1 < cols)
                printf(", ");
        }
        printf("\n");
    }
}

static int
exec_printer(void *arg, int32_t ncols,
             const char *const *values,
             const char *const *names)
{
    int *row = (int *) arg;
    printf("[exec] row %d: ", *row);
    for (int32_t i = 0; i < ncols; i++)
    {
        const char *name = names && names[i] ? names[i] : "(col)";
        const char *val = values && values[i] ? values[i] : "NULL";
        printf("%s=%s", name, val);
        if (i + 1 < ncols)
            printf(", ");
    }
    printf("\n");
    (*row)++;
    return 0;
}

int
main(void)
{
    const char *dist_dir = resolve_dist_dir();
    const char *prefix = "/tmp/pglite-capi-demo";

    printf("=== pglite C API demo ===\n");
    printf("dist:   %s\n", dist_dir);
    printf("prefix: %s\n", prefix);

    if (!prepare_prefix(prefix, dist_dir))
    {
        fprintf(stderr, "failed to prepare prefix directory\n");
        return EXIT_FAILURE;
    }

    pglite_database db = NULL;
    pglite_connection conn = NULL;
    pglite_result result = NULL;

    if (pglite_open(prefix, &db) != PGLITE_SUCCESS)
    {
        fprintf(stderr, "pglite_open failed\n");
        return EXIT_FAILURE;
    }

    if (pglite_connect(db, &conn) != PGLITE_SUCCESS)
    {
        fprintf(stderr, "pglite_connect failed\n");
        pglite_close(&db);
        return EXIT_FAILURE;
    }

    if (pglite_exec(conn,
                    "CREATE TABLE demo (id INT, name TEXT);",
                    NULL, NULL, NULL) != PGLITE_SUCCESS)
    {
        fprintf(stderr, "CREATE TABLE failed\n");
        goto cleanup;
    }

    if (pglite_exec(conn,
                    "INSERT INTO demo VALUES (1, 'Alice'), (2, 'Bob'), (3, NULL);",
                    NULL, NULL, NULL) != PGLITE_SUCCESS)
    {
        fprintf(stderr, "INSERT failed\n");
        goto cleanup;
    }

    if (pglite_query(conn,
                     "SELECT id, name FROM demo ORDER BY id;",
                     &result) != PGLITE_SUCCESS)
    {
        fprintf(stderr, "SELECT failed\n");
        goto cleanup;
    }

    print_result(result);
    pglite_destroy_result(&result);

    int row_idx = 0;
    if (pglite_exec(conn,
                    "SELECT current_database() AS db;",
                    exec_printer, &row_idx, NULL) != PGLITE_SUCCESS)
    {
        fprintf(stderr, "pglite_exec callback failed\n");
        goto cleanup;
    }

cleanup:
    if (result)
        pglite_destroy_result(&result);
    if (conn)
        pglite_disconnect(&conn);
    if (db)
        pglite_close(&db);

    return 0;
}


