#include "postgres.h"

#include "lib/stringinfo.h"
#include "miscadmin.h"
#include "tcop/utility.h"
#include "utils/builtins.h"
#include "utils/memutils.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "../pglite/includes/pglite.h"
#include "../pglite/includes/pglite-native.h"
#include "pglite/result_hook.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef struct pglite_db_internal {
    MemoryContext ctx;
    char *prefix;
    char *pgdata;
    char *default_dbname;
    char *default_username;
    bool initialized;
} pglite_db_internal;

typedef struct pglite_conn_internal {
    MemoryContext ctx;
    pglite_database owner;
    char *dbname;
    char *username;
} pglite_conn_internal;

typedef struct pglite_result_internal {
    MemoryContext ctx;
    int32 column_count;
    int64_t row_count;
    int64_t row_capacity;
    PgliteResultField *columns;
    char **values;
    int *lengths;
    bool *is_null;
    char *error_message;
} pglite_result_internal;

typedef struct pglite_result_builder {
    pglite_result_internal *result;
    bool saw_description;
} pglite_result_builder;

typedef struct pglite_exec_builder {
    pglite_exec_callback callback;
    void *callback_arg;
    char **column_names;
    int32 column_count;
} pglite_exec_builder;

typedef struct pglite_stmt_internal {
    MemoryContext ctx;
    pglite_connection connection;
    char *name;
} pglite_stmt_internal;

static uint32 pglite_stmt_counter = 0;

static MemoryContext
pglite_api_context(void)
{
    static MemoryContext api_ctx = NULL;

    if (api_ctx == NULL)
        api_ctx = AllocSetContextCreate(TopMemoryContext,
                                        "pglite_api",
                                        ALLOCSET_DEFAULT_SIZES);
    return api_ctx;
}

static void
pglite_free_string_array(char **items, int count)
{
    if (!items)
        return;
    for (int i = 0; i < count; i++)
    {
        if (items[i])
            pfree(items[i]);
    }
    pfree(items);
}

static void
pglite_builder_row_description(void *arg, int field_count, const PgliteResultField *fields)
{
    pglite_result_builder *builder = (pglite_result_builder *) arg;
    pglite_result_internal *result = builder->result;

    if (!result)
        return;

    MemoryContext old = MemoryContextSwitchTo(result->ctx);

    result->column_count = field_count;
    if (field_count > 0)
    {
        result->columns = (PgliteResultField *)
            palloc0(sizeof(PgliteResultField) * field_count);
        result->values = NULL;
        result->lengths = NULL;
        result->is_null = NULL;

        for (int i = 0; i < field_count; i++)
        {
            result->columns[i].table_oid = fields[i].table_oid;
            result->columns[i].column_attno = fields[i].column_attno;
            result->columns[i].type_oid = fields[i].type_oid;
            result->columns[i].type_len = fields[i].type_len;
            result->columns[i].type_mod = fields[i].type_mod;
            result->columns[i].format_code = fields[i].format_code;
            if (fields[i].name)
                result->columns[i].name = pstrdup(fields[i].name);
        }
    }

    MemoryContextSwitchTo(old);
    builder->saw_description = true;
}

static bool
pglite_result_ensure_capacity(pglite_result_internal *result, int64_t required_rows)
{
    if (result->column_count <= 0)
        return true;

    if (required_rows <= result->row_capacity)
        return true;

    int64_t new_capacity = result->row_capacity > 0 ? result->row_capacity : 16;
    while (new_capacity < required_rows)
        new_capacity *= 2;

    int64_t total_cells = new_capacity * result->column_count;

    result->values = result->values
        ? (char **) repalloc(result->values, sizeof(char *) * total_cells)
        : (char **) palloc(sizeof(char *) * total_cells);
    result->lengths = result->lengths
        ? (int *) repalloc(result->lengths, sizeof(int) * total_cells)
        : (int *) palloc(sizeof(int) * total_cells);
    result->is_null = result->is_null
        ? (bool *) repalloc(result->is_null, sizeof(bool) * total_cells)
        : (bool *) palloc(sizeof(bool) * total_cells);

    /* Initialize newly-added slots */
    int64_t old_cells = result->row_capacity * result->column_count;
    for (int64_t i = old_cells; i < total_cells; i++)
    {
        result->values[i] = NULL;
        result->lengths[i] = 0;
        result->is_null[i] = true;
    }

    result->row_capacity = new_capacity;
    return true;
}

static void
pglite_builder_data_row(void *arg, int field_count, const char *const *values,
                        const int *lengths, const int16_t *formats)
{
    pglite_result_builder *builder = (pglite_result_builder *) arg;
    pglite_result_internal *result = builder->result;

    if (!result || field_count <= 0)
        return;

    if (!builder->saw_description)
        return;

    MemoryContext old = MemoryContextSwitchTo(result->ctx);

    if (!pglite_result_ensure_capacity(result, result->row_count + 1))
    {
        MemoryContextSwitchTo(old);
        ereport(ERROR,
                (errmsg("pglite result allocation failed")));
    }

    int64_t base = result->row_count * result->column_count;

    for (int i = 0; i < result->column_count; i++)
    {
        int64_t idx = base + i;
        if (i >= field_count || lengths[i] < 0 || values[i] == NULL)
        {
            result->values[idx] = NULL;
            result->lengths[idx] = 0;
            result->is_null[idx] = true;
            continue;
        }

        int copy_len = lengths[i];
        char *copy = (char *) palloc(copy_len + 1);
        memcpy(copy, values[i], copy_len);
        copy[copy_len] = '\0';

        result->values[idx] = copy;
        result->lengths[idx] = copy_len;
        result->is_null[idx] = false;
    }

    result->row_count += 1;
    MemoryContextSwitchTo(old);
}

static void
pglite_exec_row_description(void *arg, int field_count, const PgliteResultField *fields)
{
    pglite_exec_builder *builder = (pglite_exec_builder *) arg;

    builder->column_count = field_count;
    pglite_free_string_array(builder->column_names, field_count);
    builder->column_names = NULL;

    if (field_count <= 0)
        return;

    builder->column_names = (char **) palloc0(sizeof(char *) * field_count);
    for (int i = 0; i < field_count; i++)
    {
        if (fields[i].name)
            builder->column_names[i] = pstrdup(fields[i].name);
    }
}

static void
pglite_exec_data_row(void *arg, int field_count, const char *const *values,
                     const int *lengths, const int16_t *formats)
{
    pglite_exec_builder *builder = (pglite_exec_builder *) arg;

    if (!builder->callback || field_count <= 0)
        return;

    char **row_values = (char **) palloc0(sizeof(char *) * field_count);

    for (int i = 0; i < field_count; i++)
    {
        if (!values || i >= field_count || lengths[i] < 0 || values[i] == NULL)
        {
            row_values[i] = NULL;
            continue;
        }

        int copy_len = lengths[i];
        row_values[i] = (char *) palloc(copy_len + 1);
        memcpy(row_values[i], values[i], copy_len);
        row_values[i][copy_len] = '\0';
    }

    int cb_rc = builder->callback(builder->callback_arg,
                                  field_count,
                                  (const char *const *) row_values,
                                  (const char *const *) builder->column_names);
    pglite_free_string_array(row_values, field_count);

    if (cb_rc != 0)
        ereport(ERROR,
                (errmsg("pglite_exec callback requested abort")));
}

static void
pglite_exec_error(void *arg, const char *message)
{
    (void) arg;
    ereport(ERROR,
            (errmsg_internal("%s", message ? message : "pglite error")));
}

static bool
write_sql_to_stream(FILE *stream, const char *sql)
{
    size_t len = strlen(sql);
    if (fwrite(sql, 1, len, stream) != len)
        return false;

    if (len == 0 || sql[len - 1] != '\n')
    {
        if (fputc('\n', stream) == EOF)
            return false;
    }

    fflush(stream);
    rewind(stream);
    return true;
}

static pglite_state
pglite_run_sql_with_hook(pglite_connection conn, const char *sql,
                         PgliteProtoHook *hook, char **out_error)
{
    FILE *stream = tmpfile();
    pglite_state state = PGLITE_ERROR;

    if (out_error)
        *out_error = NULL;

    if (!stream)
        return PGLITE_ERROR;

    if (!write_sql_to_stream(stream, sql))
    {
        fclose(stream);
        return PGLITE_ERROR;
    }

    PG_TRY();
    {
        if (hook)
            pglite_proto_install_hook(hook);

        int rc = pgl_run_sql_stream(stream, conn->dbname, conn->username);
        state = (rc == 0) ? PGLITE_SUCCESS : PGLITE_ERROR;

        if (hook)
            pglite_proto_clear_hook(hook);
    }
    PG_CATCH();
    {
        ErrorData *edata = CopyErrorData();
        if (hook)
            pglite_proto_clear_hook(hook);

        if (out_error && edata && edata->message)
            *out_error = MemoryContextStrdup(pglite_api_context(), edata->message);

        FlushErrorState();
        FreeErrorData(edata);
        state = PGLITE_ERROR;
    }
    PG_END_TRY();

    fclose(stream);
    return state;
}

static const char *
pglite_default_user(void)
{
    const char *env = getenv("PGUSER");
    return (env && *env) ? env : "postgres";
}

static const char *
pglite_default_db(void)
{
    const char *env = getenv("PGDATABASE");
    return (env && *env) ? env : "template1";
}

static void
pglite_apply_prefix(const char *prefix)
{
    if (!prefix || !*prefix)
        return;

    char data_dir[PATH_MAX];
    snprintf(data_dir, sizeof(data_dir), "%s/base", prefix);

    setenv("PREFIX", prefix, 1);
    setenv("PGSYSCONFDIR", prefix, 1);
    setenv("PGDATA", data_dir, 1);
    setenv("PGUSER", "postgres", 1);
    setenv("PGDATABASE", "template1", 1);
    setenv("PGCLIENTENCODING", "UTF8", 1);
    setenv("LC_ALL", "C", 1);
}

static bool
pglite_bootstrap_engine(const char *path)
{
    static bool initialized = false;
    static char active_prefix[PATH_MAX];

    if (initialized)
    {
        if (strncmp(active_prefix, path, PATH_MAX) != 0)
            ereport(ERROR,
                    (errmsg("pglite engine already started with prefix \"%s\"", active_prefix)));
        return true;
    }

    pglite_apply_prefix(path);

    if (pgl_native_startup(path, pglite_default_db()) != 0)
        return false;

    if (pgl_native_initdb_if_needed() < 0)
        return false;

    strlcpy(active_prefix, path, sizeof(active_prefix));
    initialized = true;
    return true;
}

PGLITE_API pglite_state
pglite_open(const char *path, pglite_database *out_db)
{
    if (!path || !out_db)
        return PGLITE_ERROR;

    *out_db = NULL;
    MemoryContext ctx = pglite_api_context();

    if (!pglite_bootstrap_engine(path))
        return PGLITE_ERROR;

    pglite_db_internal *db = (pglite_db_internal *)
        MemoryContextAllocZero(ctx, sizeof(pglite_db_internal));

    db->ctx = ctx;
    db->prefix = MemoryContextStrdup(ctx, path);

    {
        char data_dir[PATH_MAX];
        snprintf(data_dir, sizeof(data_dir), "%s/base", path);
        db->pgdata = MemoryContextStrdup(ctx, data_dir);
    }

    db->default_dbname = MemoryContextStrdup(ctx, pglite_default_db());
    db->default_username = MemoryContextStrdup(ctx, pglite_default_user());
    db->initialized = true;

    *out_db = db;
    return PGLITE_SUCCESS;
}

PGLITE_API void
pglite_close(pglite_database *db_ptr)
{
    if (!db_ptr || !*db_ptr)
        return;

    pglite_db_internal *db = *db_ptr;

    if (db->prefix)
        pfree(db->prefix);
    if (db->pgdata)
        pfree(db->pgdata);
    if (db->default_dbname)
        pfree(db->default_dbname);
    if (db->default_username)
        pfree(db->default_username);

    pfree(db);
    *db_ptr = NULL;
}

PGLITE_API pglite_state
pglite_connect(pglite_database db, pglite_connection *out_conn)
{
    if (!db || !out_conn)
        return PGLITE_ERROR;

    *out_conn = NULL;
    MemoryContext ctx = pglite_api_context();

    pglite_conn_internal *conn = (pglite_conn_internal *)
        MemoryContextAllocZero(ctx, sizeof(pglite_conn_internal));

    conn->ctx = ctx;
    conn->owner = db;
    conn->dbname = MemoryContextStrdup(ctx, db->default_dbname);
    conn->username = MemoryContextStrdup(ctx, db->default_username);

    *out_conn = conn;
    return PGLITE_SUCCESS;
}

PGLITE_API void
pglite_disconnect(pglite_connection *conn_ptr)
{
    if (!conn_ptr || !*conn_ptr)
        return;

    pglite_conn_internal *conn = *conn_ptr;
    if (conn->dbname)
        pfree(conn->dbname);
    if (conn->username)
        pfree(conn->username);
    pfree(conn);
    *conn_ptr = NULL;
}

PGLITE_API pglite_state
pglite_exec(pglite_connection conn, const char *sql,
            pglite_exec_callback callback, void *user_data, char **out_error)
{
    if (!conn || !sql)
        return PGLITE_ERROR;

    pglite_exec_builder builder = {
        .callback = callback,
        .callback_arg = user_data,
        .column_names = NULL,
        .column_count = 0
    };

    PgliteProtoHook hook = {
        .on_row_description = pglite_exec_row_description,
        .on_data_row = pglite_exec_data_row,
        .on_error_message = pglite_exec_error,
        .arg = &builder
    };

    pglite_state state = pglite_run_sql_with_hook(conn, sql, &hook, out_error);
    pglite_free_string_array(builder.column_names, builder.column_count);
    return state;
}

PGLITE_API pglite_state
pglite_prepare(pglite_connection conn, const char *statement_name,
               const char *sql, pglite_statement *out_stmt)
{
    if (!conn || !sql || !out_stmt)
        return PGLITE_ERROR;

    *out_stmt = NULL;

    char generated_name[64];
    const char *effective_name = statement_name;

    if (!effective_name || !*effective_name)
    {
        snprintf(generated_name, sizeof(generated_name),
                 "pglite_stmt_%u", ++pglite_stmt_counter);
        effective_name = generated_name;
    }

    StringInfoData buf;
    initStringInfo(&buf);

    appendStringInfo(&buf, "PREPARE %s AS %s",
                     quote_identifier(effective_name),
                     sql);

    pglite_state state = pglite_run_sql_with_hook(conn, buf.data, NULL, NULL);
    pfree(buf.data);

    if (state != PGLITE_SUCCESS)
        return state;

    pglite_stmt_internal *stmt = (pglite_stmt_internal *)
        MemoryContextAllocZero(pglite_api_context(), sizeof(pglite_stmt_internal));

    stmt->ctx = pglite_api_context();
    stmt->connection = conn;
    stmt->name = MemoryContextStrdup(stmt->ctx, effective_name);

    *out_stmt = stmt;
    return PGLITE_SUCCESS;
}

PGLITE_API pglite_state
pglite_execute_prepared(pglite_statement handle, const char *const *params,
                        size_t param_count, pglite_result *out_result)
{
    if (!handle)
        return PGLITE_ERROR;

    pglite_stmt_internal *stmt = (pglite_stmt_internal *) handle;

    StringInfoData buf;
    initStringInfo(&buf);

    appendStringInfo(&buf, "EXECUTE %s", quote_identifier(stmt->name));

    if (param_count > 0)
    {
        appendStringInfoChar(&buf, '(');
        for (size_t i = 0; i < param_count; i++)
        {
            if (i > 0)
                appendStringInfoString(&buf, ", ");
            if (!params || !params[i])
            {
                appendStringInfoString(&buf, "NULL");
                continue;
            }
            char *literal = quote_literal_cstr(params[i]);
            appendStringInfoString(&buf, literal);
            pfree(literal);
        }
        appendStringInfoChar(&buf, ')');
    }

    pglite_state state;
    if (out_result)
        state = pglite_query(stmt->connection, buf.data, out_result);
    else
        state = pglite_run_sql_with_hook(stmt->connection, buf.data, NULL, NULL);
    pfree(buf.data);
    return state;
}

PGLITE_API void
pglite_statement_close(pglite_statement *stmt_ptr)
{
    if (!stmt_ptr || !*stmt_ptr)
        return;

    pglite_stmt_internal *stmt = *stmt_ptr;

    StringInfoData buf;
    initStringInfo(&buf);
    appendStringInfo(&buf, "DEALLOCATE %s", quote_identifier(stmt->name));
    pglite_run_sql_with_hook(stmt->connection, buf.data, NULL, NULL);
    pfree(buf.data);

    if (stmt->name)
        pfree(stmt->name);
    pfree(stmt);
    *stmt_ptr = NULL;
}

PGLITE_API pglite_state
pglite_query(pglite_connection conn, const char *sql, pglite_result *out_result)
{
    if (!conn || !sql)
        return PGLITE_ERROR;

    if (!out_result)
        return pglite_run_sql_with_hook(conn, sql, NULL, NULL);

    MemoryContext ctx = AllocSetContextCreate(pglite_api_context(),
                                              "pglite_result",
                                              ALLOCSET_DEFAULT_SIZES);
    pglite_result_internal *result = (pglite_result_internal *)
        MemoryContextAllocZero(ctx, sizeof(pglite_result_internal));
    result->ctx = ctx;

    pglite_result_builder builder = { .result = result, .saw_description = false };

    PgliteProtoHook hook = {
        .on_row_description = pglite_builder_row_description,
        .on_data_row = pglite_builder_data_row,
        .arg = &builder
    };

    pglite_state state = pglite_run_sql_with_hook(conn, sql, &hook, NULL);
    if (state != PGLITE_SUCCESS)
    {
        MemoryContextDelete(ctx);
        *out_result = NULL;
        return state;
    }

    *out_result = result;
    return PGLITE_SUCCESS;
}

PGLITE_API void
pglite_destroy_result(pglite_result *result_ptr)
{
    if (!result_ptr || !*result_ptr)
        return;

    pglite_result_internal *result = *result_ptr;
    MemoryContext ctx = result->ctx;
    MemoryContextDelete(ctx);
    *result_ptr = NULL;
}

PGLITE_API int64_t
pglite_result_row_count(pglite_result handle)
{
    pglite_result_internal *result = (pglite_result_internal *) handle;
    return result ? result->row_count : 0;
}

PGLITE_API int32_t
pglite_result_column_count(pglite_result handle)
{
    pglite_result_internal *result = (pglite_result_internal *) handle;
    return result ? result->column_count : 0;
}

PGLITE_API const char *
pglite_result_column_name(pglite_result handle, int32_t column_index)
{
    pglite_result_internal *result = (pglite_result_internal *) handle;
    if (!result || column_index < 0 || column_index >= result->column_count)
        return NULL;
    return result->columns[column_index].name;
}

PGLITE_API uint32_t
pglite_result_column_type(pglite_result handle, int32_t column_index)
{
    pglite_result_internal *result = (pglite_result_internal *) handle;
    if (!result || column_index < 0 || column_index >= result->column_count)
        return 0;
    return result->columns[column_index].type_oid;
}

static inline int64_t
pglite_result_cell_offset(const pglite_result_internal *result,
                          int32_t column_index, int64_t row_index)
{
    if (!result || column_index < 0 || column_index >= result->column_count)
        return -1;
    if (row_index < 0 || row_index >= result->row_count)
        return -1;
    return row_index * result->column_count + column_index;
}

PGLITE_API bool
pglite_value_is_null(pglite_result handle, int32_t column_index, int64_t row_index)
{
    pglite_result_internal *result = (pglite_result_internal *) handle;
    int64_t offset = pglite_result_cell_offset(result, column_index, row_index);
    if (!result || offset < 0)
        return true;
    return result->is_null[offset];
}

PGLITE_API const char *
pglite_value_text(pglite_result handle, int32_t column_index, int64_t row_index)
{
    pglite_result_internal *result = (pglite_result_internal *) handle;
    int64_t offset = pglite_result_cell_offset(result, column_index, row_index);
    if (!result || offset < 0 || result->is_null[offset])
        return NULL;
    return result->values[offset];
}

PGLITE_API int32_t
pglite_value_int32(pglite_result handle, int32_t column_index, int64_t row_index)
{
    const char *text = pglite_value_text(handle, column_index, row_index);
    if (!text)
        return 0;
    return (int32) strtol(text, NULL, 10);
}

PGLITE_API int64_t
pglite_value_int64(pglite_result handle, int32_t column_index, int64_t row_index)
{
    const char *text = pglite_value_text(handle, column_index, row_index);
    if (!text)
        return 0;
    return (int64) strtoll(text, NULL, 10);
}

PGLITE_API double
pglite_value_double(pglite_result handle, int32_t column_index, int64_t row_index)
{
    const char *text = pglite_value_text(handle, column_index, row_index);
    if (!text)
        return 0.0;
    return strtod(text, NULL);
}

PGLITE_API const char *
pglite_result_error_message(pglite_result handle)
{
    pglite_result_internal *result = (pglite_result_internal *) handle;
    return result ? result->error_message : NULL;
}

PGLITE_API void
pglite_free_error(char *error_message)
{
    if (error_message)
        pfree(error_message);
}


