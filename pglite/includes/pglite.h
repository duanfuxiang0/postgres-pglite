#ifndef PGLITE_H
#define PGLITE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef PGLITE_API
#if defined(_WIN32)
#ifdef PGLITE_BUILD_SHARED
#define PGLITE_API __declspec(dllexport)
#elif defined(PGLITE_USE_SHARED)
#define PGLITE_API __declspec(dllimport)
#else
#define PGLITE_API
#endif
#else
#define PGLITE_API __attribute__((visibility("default")))
#endif
#endif /* PGLITE_API */

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pglite_db_internal *pglite_database;
typedef struct pglite_conn_internal *pglite_connection;
typedef struct pglite_result_internal *pglite_result;
typedef struct pglite_stmt_internal *pglite_statement;

typedef enum pglite_state {
    PGLITE_SUCCESS = 0,
    PGLITE_ERROR = 1
} pglite_state;

typedef enum pglite_value_kind {
    /* Native C API currently supports text values only. */
    PGLITE_VALUE_TEXT = 0
} pglite_value_kind;

typedef int (*pglite_exec_callback)(
    void *user_data,
    int32_t column_count,
    const char *const *column_values,
    const char *const *column_names);

PGLITE_API pglite_state pglite_open(const char *path, pglite_database *out_db);
PGLITE_API void pglite_close(pglite_database *db);

PGLITE_API pglite_state pglite_connect(pglite_database db, pglite_connection *out_conn);
PGLITE_API void pglite_disconnect(pglite_connection *conn);

PGLITE_API pglite_state pglite_query(
    pglite_connection conn,
    const char *sql,
    pglite_result *out_result);
PGLITE_API pglite_state pglite_query_ex(
    pglite_connection conn,
    const char *sql,
    pglite_result *out_result,
    char **out_error);

PGLITE_API pglite_state pglite_exec(
    pglite_connection conn,
    const char *sql,
    pglite_exec_callback callback,
    void *user_data,
    char **out_error);

PGLITE_API pglite_state pglite_prepare(
    pglite_connection conn,
    const char *statement_name,
    const char *sql,
    pglite_statement *out_stmt);

PGLITE_API pglite_state pglite_execute_prepared(
    pglite_statement stmt,
    const char *const *params,
    size_t param_count,
    pglite_result *out_result);

PGLITE_API void pglite_statement_close(pglite_statement *stmt);

PGLITE_API void pglite_destroy_result(pglite_result *result);

PGLITE_API int64_t pglite_result_row_count(pglite_result result);
PGLITE_API int32_t pglite_result_column_count(pglite_result result);
PGLITE_API const char *pglite_result_column_name(pglite_result result, int32_t column_index);
PGLITE_API uint32_t pglite_result_column_type(pglite_result result, int32_t column_index);
PGLITE_API const char *pglite_result_command_tag(pglite_result result);

PGLITE_API bool pglite_value_is_null(
    pglite_result result,
    int32_t column_index,
    int64_t row_index);

PGLITE_API const char *pglite_value_text(
    pglite_result result,
    int32_t column_index,
    int64_t row_index);

PGLITE_API int32_t pglite_value_int32(
    pglite_result result,
    int32_t column_index,
    int64_t row_index);

PGLITE_API int64_t pglite_value_int64(
    pglite_result result,
    int32_t column_index,
    int64_t row_index);

PGLITE_API double pglite_value_double(
    pglite_result result,
    int32_t column_index,
    int64_t row_index);

PGLITE_API const char *pglite_result_error_message(pglite_result result);
PGLITE_API void pglite_free_error(char *error_message);

#ifdef __cplusplus
}
#endif

#endif /* PGLITE_H */
