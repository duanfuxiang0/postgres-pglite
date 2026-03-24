#include "postgres.h"

#include "lib/stringinfo.h"
#include "miscadmin.h"
#include "storage/ipc.h"
#include "tcop/utility.h"
#include "utils/builtins.h"
#include "utils/memutils.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "../pglite/includes/pglite.h"
#include "../pglite/includes/pglite-native.h"
#include "pglite/result_hook.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

/* pglite-native error cleanup helper (see pglite-native/pgl_interactive_one.c). */
extern void clear_error(void);

typedef struct pglite_db_internal {
    MemoryContext ctx;
    char *prefix;
    char *pgdata;
    char *default_dbname;
    char *default_username;
    uint64 generation;
    bool initialized;
} pglite_db_internal;

typedef struct pglite_conn_internal {
    MemoryContext ctx;
    pglite_database owner;
    char *dbname;
    char *username;
    uint64 generation;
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
    char *command_tag;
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
    char **out_error;
} pglite_exec_builder;

typedef struct pglite_stmt_internal {
    MemoryContext ctx;
    pglite_connection connection;
    char *name;
    uint64 generation;
} pglite_stmt_internal;

static uint32 pglite_stmt_counter = 0;

typedef enum PgliteRuntimeState {
    PGLITE_RUNTIME_CLOSED = 0,
    PGLITE_RUNTIME_OPENING,
    PGLITE_RUNTIME_BOOTSTRAPPING,
    PGLITE_RUNTIME_READY,
    PGLITE_RUNTIME_EXECUTING,
    PGLITE_RUNTIME_BROKEN,
    PGLITE_RUNTIME_CLOSING
} PgliteRuntimeState;

typedef enum PgliteResultClass {
    PGLITE_RESULT_SUCCESS = 0,
    PGLITE_RESULT_OPERATION_ERROR,
    PGLITE_RESULT_RUNTIME_BROKEN,
    PGLITE_RESULT_API_MISUSE
} PgliteResultClass;

static PgliteRuntimeState pglite_runtime_state = PGLITE_RUNTIME_CLOSED;
static PgliteResultClass pglite_last_result_class = PGLITE_RESULT_SUCCESS;
static volatile uint32 pglite_operation_in_flight = 0;
static uint64 pglite_runtime_generation = 0;
static pglite_db_internal *pglite_active_db = NULL;
static pglite_conn_internal *pglite_active_conn = NULL;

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
pglite_set_result_class(PgliteResultClass result_class)
{
    pglite_last_result_class = result_class;
}

static void
pglite_set_error(char **out_error, const char *message)
{
    if (!out_error || *out_error != NULL || !message)
        return;

    *out_error = MemoryContextStrdup(pglite_api_context(), message);
}

static bool
pglite_begin_operation(char **out_error)
{
    uint32 expected = 0;

    if (!__atomic_compare_exchange_n(&pglite_operation_in_flight,
                                     &expected,
                                     1,
                                     false,
                                     __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE))
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        pglite_set_error(out_error, "pglite operation already in progress");
        return false;
    }
    return true;
}

static void
pglite_end_operation(void)
{
    __atomic_store_n(&pglite_operation_in_flight, 0, __ATOMIC_RELEASE);
}

static bool
pglite_require_runtime_ready(char **out_error)
{
    if (pglite_runtime_state == PGLITE_RUNTIME_BROKEN)
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        pglite_set_error(out_error, "runtime is BROKEN; only disconnect/close are allowed");
        return false;
    }

    if (pglite_runtime_state != PGLITE_RUNTIME_READY)
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        pglite_set_error(out_error, "runtime is not READY");
        return false;
    }

    return true;
}

static bool
pglite_conn_is_active(const pglite_conn_internal *conn)
{
    if (conn == NULL)
        return false;

    return conn->generation == pglite_runtime_generation;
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

static inline bool
pglite_cell_is_binary(const int16_t *formats, int field_index)
{
    return formats != NULL && formats[field_index] == 1;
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
            if (fields[i].format_code == 1)
                ereport(ERROR,
                        (errmsg("binary result format is not supported by pglite native API")));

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

        if (pglite_cell_is_binary(formats, i))
            ereport(ERROR,
                    (errmsg("binary result format is not supported by pglite native API")));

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
pglite_builder_error(void *arg, const char *message)
{
    pglite_result_builder *builder = (pglite_result_builder *) arg;
    pglite_result_internal *result = builder ? builder->result : NULL;
    const char *msg = message ? message : "pglite error";

    if (!result)
        return;

    MemoryContext old = MemoryContextSwitchTo(result->ctx);
    if (result->error_message)
        pfree(result->error_message);
    result->error_message = pstrdup(msg);
    MemoryContextSwitchTo(old);
}

static void
pglite_builder_command_complete(void *arg, const char *command_tag)
{
    pglite_result_builder *builder = (pglite_result_builder *) arg;
    pglite_result_internal *result = builder ? builder->result : NULL;

    if (!result)
        return;

    MemoryContext old = MemoryContextSwitchTo(result->ctx);
    if (result->command_tag)
        pfree(result->command_tag);
    result->command_tag = pstrdup(command_tag ? command_tag : "");
    MemoryContextSwitchTo(old);
}

static void
pglite_exec_row_description(void *arg, int field_count, const PgliteResultField *fields)
{
    pglite_exec_builder *builder = (pglite_exec_builder *) arg;
    int32 old_column_count = builder->column_count;

    pglite_free_string_array(builder->column_names, old_column_count);
    builder->column_names = NULL;
    builder->column_count = field_count;

    if (field_count <= 0)
        return;

    builder->column_names = (char **) palloc0(sizeof(char *) * field_count);
    for (int i = 0; i < field_count; i++)
    {
        if (fields[i].format_code == 1)
            ereport(ERROR,
                    (errmsg("binary result format is not supported by pglite native API")));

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

        if (pglite_cell_is_binary(formats, i))
            ereport(ERROR,
                    (errmsg("binary result format is not supported by pglite native API")));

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
    pglite_exec_builder *builder = (pglite_exec_builder *) arg;
    char **out_error = builder ? builder->out_error : NULL;

    if (!out_error || *out_error != NULL)
        return;

    *out_error = MemoryContextStrdup(pglite_api_context(),
                                     message ? message : "pglite error");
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

static bool
pglite_sql_starts_with_copy(const char *sql)
{
	const unsigned char *p = (const unsigned char *) sql;

	if (p == NULL)
		return false;

	while (*p != '\0')
	{
		while (isspace(*p))
			p++;

		if (p[0] == '-' && p[1] == '-')
		{
			p += 2;
			while (*p != '\0' && *p != '\n')
				p++;
			continue;
		}

		if (p[0] == '/' && p[1] == '*')
		{
			p += 2;
			while (*p != '\0')
			{
				if (p[0] == '*' && p[1] == '/')
				{
					p += 2;
					break;
				}
				p++;
			}
			continue;
		}

		if (p[0] == ';')
		{
			p++;
			continue;
		}

		break;
	}

	if (pg_strncasecmp((const char *) p, "copy", 4) != 0)
		return false;

	return p[4] == '\0' || isspace(p[4]) || p[4] == '(';
}

static pglite_state
pglite_run_sql_with_hook(pglite_connection conn, const char *sql,
                         PgliteProtoHook *hook, char **out_error)
{
	FILE *stream = tmpfile();
	pglite_state state = PGLITE_ERROR;
	bool hook_installed = false;
	int proc_exit_code = 0;
	PgliteTerminationKind term_kind = PGLITE_TERM_NONE;

    if (out_error)
        *out_error = NULL;

    pglite_set_result_class(PGLITE_RESULT_OPERATION_ERROR);

    if (!stream)
        return PGLITE_ERROR;

    if (!write_sql_to_stream(stream, sql))
    {
        fclose(stream);
        return PGLITE_ERROR;
    }

	pglite_reset_last_termination();

    PG_TRY();
    {
        if (hook)
        {
            if (!pglite_proto_install_hook(hook))
            {
                pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
                pglite_set_error(out_error, "pglite protocol hook is already active");
                fclose(stream);
                return PGLITE_ERROR;
            }
            hook_installed = true;
        }

        int rc = pgl_run_sql_stream(stream, conn->dbname, conn->username);
        if (rc == 0)
        {
            pglite_set_result_class(PGLITE_RESULT_SUCCESS);
            state = PGLITE_SUCCESS;
        }
		else if (pglite_consume_last_termination(&term_kind, &proc_exit_code))
		{
			char errbuf[160];

			if (term_kind == PGLITE_TERM_PANIC)
				snprintf(errbuf, sizeof(errbuf),
						 "backend terminated via PANIC; runtime is BROKEN");
			else
				snprintf(errbuf, sizeof(errbuf),
						 "backend terminated via proc_exit(%d); runtime is BROKEN",
						 proc_exit_code);
			pglite_set_result_class(PGLITE_RESULT_RUNTIME_BROKEN);
			pglite_set_error(out_error, errbuf);
			pglite_runtime_state = PGLITE_RUNTIME_BROKEN;
            state = PGLITE_ERROR;
        }
        else
            state = PGLITE_ERROR;

        if (hook_installed)
            pglite_proto_clear_hook(hook);
    }
    PG_CATCH();
    {
        ErrorData *edata = CopyErrorData();

        if (hook_installed)
            pglite_proto_emit_error((edata && edata->message) ? edata->message
                                                              : "pglite error");

        if (hook_installed)
            pglite_proto_clear_hook(hook);

        if (out_error && *out_error == NULL && edata && edata->message)
            *out_error = MemoryContextStrdup(pglite_api_context(), edata->message);

        FreeErrorData(edata);
        /* Ensure the embedded backend returns to a clean state for subsequent calls. */
        clear_error();
        pglite_set_result_class(PGLITE_RESULT_OPERATION_ERROR);
        state = PGLITE_ERROR;
    }
    PG_END_TRY();

    fclose(stream);
    return state;
}

static pglite_state
pglite_run_sql_boundary_owned(pglite_connection conn, const char *sql,
                              pglite_result *out_result, char **out_error)
{
    if (out_error)
    {
        *out_error = NULL;
    }
    if (out_result)
    {
        *out_result = NULL;
    }

	if (!out_result)
	{
		pglite_state state;

		if (pglite_sql_starts_with_copy(sql))
		{
			pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
			pglite_set_error(out_error,
							 "COPY is not supported in pglite native host ABI yet");
			return PGLITE_ERROR;
		}

		pglite_runtime_state = PGLITE_RUNTIME_EXECUTING;
		state = pglite_run_sql_with_hook(conn, sql, NULL, out_error);
			if (pglite_runtime_state != PGLITE_RUNTIME_BROKEN)
				pglite_runtime_state = PGLITE_RUNTIME_READY;
			return state;
		}

    MemoryContext ctx = AllocSetContextCreate(pglite_api_context(),
                                              "pglite_result",
                                              ALLOCSET_DEFAULT_SIZES);
    pglite_result_internal *result = (pglite_result_internal *)
        MemoryContextAllocZero(ctx, sizeof(pglite_result_internal));
    result->ctx = ctx;

	pglite_result_builder builder = { .result = result, .saw_description = false };

	if (pglite_sql_starts_with_copy(sql))
	{
		pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
		pglite_set_error(out_error,
						 "COPY is not supported in pglite native host ABI yet");
		MemoryContextDelete(ctx);
		return PGLITE_ERROR;
	}

	PgliteProtoHook hook = {
        .on_row_description = pglite_builder_row_description,
        .on_data_row = pglite_builder_data_row,
        .on_command_complete = pglite_builder_command_complete,
        .on_error_message = pglite_builder_error,
        .arg = &builder
    };

    pglite_runtime_state = PGLITE_RUNTIME_EXECUTING;
    pglite_state state = pglite_run_sql_with_hook(conn, sql, &hook, out_error);
    if (pglite_runtime_state != PGLITE_RUNTIME_BROKEN)
        pglite_runtime_state = PGLITE_RUNTIME_READY;

    if (state != PGLITE_SUCCESS)
    {
        if (out_error && *out_error == NULL &&
            result->error_message && *result->error_message)
            *out_error = MemoryContextStrdup(pglite_api_context(),
                                             result->error_message);
        MemoryContextDelete(ctx);
        return state;
    }

    *out_result = result;
    pglite_set_result_class(PGLITE_RESULT_SUCCESS);
    return PGLITE_SUCCESS;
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

static const char *
pglite_normalize_prefix(const char *prefix, char *buf, size_t buflen)
{
    size_t cwd_len;
    size_t prefix_len;

    if (!prefix || !*prefix)
        return prefix;

    if (prefix[0] == '/')
        return prefix;

    if (!buf || buflen == 0)
        return prefix;

    if (!getcwd(buf, buflen))
        return prefix;

    cwd_len = strlen(buf);
    prefix_len = strlen(prefix);
    if (cwd_len + 1 + prefix_len + 1 > buflen)
        return prefix;

    buf[cwd_len] = '/';
    memcpy(buf + cwd_len + 1, prefix, prefix_len + 1);
    return buf;
}

static void
pglite_apply_prefix(const char *prefix)
{
    char normalized_prefix[PATH_MAX];
    const char *effective_prefix;
    if (!prefix || !*prefix)
        return;

    effective_prefix = pglite_normalize_prefix(prefix,
                                               normalized_prefix,
                                               sizeof(normalized_prefix));

    char data_dir[PATH_MAX];
    snprintf(data_dir, sizeof(data_dir), "%s/base", effective_prefix);

    setenv("PREFIX", effective_prefix, 1);
    setenv("PGSYSCONFDIR", effective_prefix, 1);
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
    char normalized_prefix[PATH_MAX];
    const char *effective_path;

    effective_path = pglite_normalize_prefix(path,
                                             normalized_prefix,
                                             sizeof(normalized_prefix));

	if (initialized)
	{
		if (strncmp(active_prefix, effective_path, PATH_MAX) != 0)
		{
			pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
			return false;
		}
		return true;
	}

    pglite_apply_prefix(path);

	pglite_runtime_state = PGLITE_RUNTIME_OPENING;

	if (pgl_native_startup(effective_path, pglite_default_db()) != 0)
		return false;

	pglite_runtime_state = PGLITE_RUNTIME_BOOTSTRAPPING;

	if (pgl_native_initdb_if_needed() < 0)
		return false;

	strlcpy(active_prefix, effective_path, sizeof(active_prefix));
	initialized = true;
	return true;
}

PGLITE_API pglite_state
pglite_open(const char *path, pglite_database *out_db)
{
    char normalized_prefix[PATH_MAX];
    const char *effective_path;
    bool bootstrap_ok = false;

    if (!path || !out_db)
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        return PGLITE_ERROR;
    }

	*out_db = NULL;

	/*
	 * initdb/bootstrap can run with ExitOnAnyError=true, but host-side open
	 * validations must not inherit that sticky mode.
	 */
	ExitOnAnyError = false;

	if (!pglite_begin_operation(NULL))
		return PGLITE_ERROR;

    if (pglite_runtime_state != PGLITE_RUNTIME_CLOSED)
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        pglite_end_operation();
        return PGLITE_ERROR;
    }

    effective_path = pglite_normalize_prefix(path,
                                             normalized_prefix,
                                             sizeof(normalized_prefix));

    MemoryContext ctx = pglite_api_context();

    PG_TRY();
    {
        bootstrap_ok = pglite_bootstrap_engine(effective_path);
    }
    PG_CATCH();
    {
        bootstrap_ok = false;
        clear_error();
        pglite_set_result_class(PGLITE_RESULT_OPERATION_ERROR);
    }
    PG_END_TRY();

    if (!bootstrap_ok)
    {
        if (pglite_runtime_state != PGLITE_RUNTIME_BROKEN)
            pglite_runtime_state = PGLITE_RUNTIME_CLOSED;
        pglite_end_operation();
        return PGLITE_ERROR;
    }

    pglite_db_internal *db = (pglite_db_internal *)
        MemoryContextAllocZero(ctx, sizeof(pglite_db_internal));

    db->ctx = ctx;
    db->prefix = MemoryContextStrdup(ctx, effective_path);

    {
        char data_dir[PATH_MAX];
        snprintf(data_dir, sizeof(data_dir), "%s/base", effective_path);
        db->pgdata = MemoryContextStrdup(ctx, data_dir);
    }

    db->default_dbname = MemoryContextStrdup(ctx, pglite_default_db());
    db->default_username = MemoryContextStrdup(ctx, pglite_default_user());
    db->generation = ++pglite_runtime_generation;
    db->initialized = true;

    *out_db = db;
    pglite_active_db = db;
    pglite_active_conn = NULL;
    pglite_runtime_state = PGLITE_RUNTIME_READY;
    pglite_set_result_class(PGLITE_RESULT_SUCCESS);
    pglite_end_operation();
    return PGLITE_SUCCESS;
}

PGLITE_API void
pglite_close(pglite_database *db_ptr)
{
    if (!db_ptr || !*db_ptr)
        return;

    if (!pglite_begin_operation(NULL))
        return;

    if (pglite_runtime_state != PGLITE_RUNTIME_READY &&
        pglite_runtime_state != PGLITE_RUNTIME_BROKEN &&
        pglite_runtime_state != PGLITE_RUNTIME_CLOSED)
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        pglite_end_operation();
        return;
    }

    pglite_db_internal *db = *db_ptr;
    pglite_runtime_state = PGLITE_RUNTIME_CLOSING;
    pglite_active_conn = NULL;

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
    pglite_active_db = NULL;
    pglite_runtime_state = PGLITE_RUNTIME_CLOSED;
    pglite_set_result_class(PGLITE_RESULT_SUCCESS);
    pglite_end_operation();
}

PGLITE_API pglite_state
pglite_connect(pglite_database db, pglite_connection *out_conn)
{
    if (!db || !out_conn)
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        return PGLITE_ERROR;
    }

    *out_conn = NULL;

    if (!pglite_begin_operation(NULL))
        return PGLITE_ERROR;

    if (!pglite_require_runtime_ready(NULL))
    {
        pglite_end_operation();
        return PGLITE_ERROR;
    }

    if (db != pglite_active_db || db->generation != pglite_runtime_generation)
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        pglite_end_operation();
        return PGLITE_ERROR;
    }

    if (pglite_active_conn != NULL &&
        pglite_conn_is_active(pglite_active_conn))
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        pglite_end_operation();
        return PGLITE_ERROR;
    }

    MemoryContext ctx = pglite_api_context();

    pglite_conn_internal *conn = (pglite_conn_internal *)
        MemoryContextAllocZero(ctx, sizeof(pglite_conn_internal));

    conn->ctx = ctx;
    conn->owner = db;
    conn->dbname = MemoryContextStrdup(ctx, db->default_dbname);
    conn->username = MemoryContextStrdup(ctx, db->default_username);
    conn->generation = db->generation;

    *out_conn = conn;
    pglite_active_conn = conn;
    pglite_set_result_class(PGLITE_RESULT_SUCCESS);
    pglite_end_operation();
    return PGLITE_SUCCESS;
}

PGLITE_API void
pglite_disconnect(pglite_connection *conn_ptr)
{
    if (!conn_ptr || !*conn_ptr)
        return;

    if (!pglite_begin_operation(NULL))
        return;

    pglite_conn_internal *conn = *conn_ptr;
    if (pglite_active_conn == conn)
        pglite_active_conn = NULL;

    if (conn->dbname)
        pfree(conn->dbname);
    if (conn->username)
        pfree(conn->username);
    pfree(conn);
    *conn_ptr = NULL;
    pglite_set_result_class(PGLITE_RESULT_SUCCESS);
    pglite_end_operation();
}

PGLITE_API pglite_state
pglite_exec(pglite_connection conn, const char *sql,
            pglite_exec_callback callback, void *user_data, char **out_error)
{
    if (!conn || !sql)
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        return PGLITE_ERROR;
    }

    if (out_error)
        *out_error = NULL;

    if (!pglite_begin_operation(out_error))
        return PGLITE_ERROR;

    if (!pglite_require_runtime_ready(out_error))
    {
        pglite_end_operation();
        return PGLITE_ERROR;
    }

	if (!pglite_conn_is_active(conn))
	{
		pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
		pglite_set_error(out_error, "connection handle is not active");
		pglite_end_operation();
		return PGLITE_ERROR;
	}

	if (pglite_sql_starts_with_copy(sql))
	{
		pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
		pglite_set_error(out_error,
						 "COPY is not supported in pglite native host ABI yet");
		pglite_end_operation();
		return PGLITE_ERROR;
	}

    pglite_exec_builder builder = {
        .callback = callback,
        .callback_arg = user_data,
        .column_names = NULL,
        .column_count = 0,
        .out_error = out_error
    };

    PgliteProtoHook hook = {
        .on_row_description = pglite_exec_row_description,
        .on_data_row = pglite_exec_data_row,
        .on_error_message = pglite_exec_error,
        .arg = &builder
    };

    pglite_runtime_state = PGLITE_RUNTIME_EXECUTING;
    pglite_state state = pglite_run_sql_with_hook(conn, sql, &hook, out_error);
    if (pglite_runtime_state != PGLITE_RUNTIME_BROKEN)
        pglite_runtime_state = PGLITE_RUNTIME_READY;

    pglite_free_string_array(builder.column_names, builder.column_count);
    pglite_end_operation();
    return state;
}

PGLITE_API pglite_state
pglite_prepare(pglite_connection conn, const char *statement_name,
               const char *sql, pglite_statement *out_stmt)
{
    if (!conn || !sql || !out_stmt)
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        return PGLITE_ERROR;
    }

    *out_stmt = NULL;

    if (!pglite_begin_operation(NULL))
        return PGLITE_ERROR;

    if (!pglite_require_runtime_ready(NULL))
    {
        pglite_end_operation();
        return PGLITE_ERROR;
    }

	if (!pglite_conn_is_active(conn))
	{
		pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
		pglite_end_operation();
		return PGLITE_ERROR;
	}

	if (pglite_sql_starts_with_copy(sql))
	{
		pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
		pglite_end_operation();
		return PGLITE_ERROR;
	}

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

    pglite_runtime_state = PGLITE_RUNTIME_EXECUTING;
    pglite_state state = pglite_run_sql_with_hook(conn, buf.data, NULL, NULL);
    if (pglite_runtime_state != PGLITE_RUNTIME_BROKEN)
        pglite_runtime_state = PGLITE_RUNTIME_READY;

    pfree(buf.data);

    if (state != PGLITE_SUCCESS)
    {
        pglite_end_operation();
        return state;
    }

    pglite_stmt_internal *stmt = (pglite_stmt_internal *)
        MemoryContextAllocZero(pglite_api_context(), sizeof(pglite_stmt_internal));

    stmt->ctx = pglite_api_context();
    stmt->connection = conn;
    stmt->name = MemoryContextStrdup(stmt->ctx, effective_name);
    stmt->generation = conn->generation;

    *out_stmt = stmt;
    pglite_set_result_class(PGLITE_RESULT_SUCCESS);
    pglite_end_operation();
    return PGLITE_SUCCESS;
}

static pglite_state
pglite_build_execute_sql(pglite_stmt_internal *stmt,
                         const char *const *params,
                         size_t param_count,
                         char **out_sql)
{
    pglite_state state = PGLITE_ERROR;
    MemoryContext tmp_ctx;
    MemoryContext old_ctx;

    *out_sql = NULL;

    tmp_ctx = AllocSetContextCreate(pglite_api_context(),
                                    "pglite_execute_sql",
                                    ALLOCSET_DEFAULT_SIZES);
    old_ctx = MemoryContextSwitchTo(tmp_ctx);

    PG_TRY();
    {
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

        *out_sql = MemoryContextStrdup(pglite_api_context(), buf.data);
        state = PGLITE_SUCCESS;
    }
    PG_CATCH();
    {
        clear_error();
        pglite_set_result_class(PGLITE_RESULT_OPERATION_ERROR);
        state = PGLITE_ERROR;
    }
    PG_END_TRY();

    MemoryContextSwitchTo(old_ctx);
    MemoryContextDelete(tmp_ctx);
    return state;
}

PGLITE_API pglite_state
pglite_execute_prepared(pglite_statement handle, const char *const *params,
                        size_t param_count, pglite_result *out_result)
{
    pglite_stmt_internal *stmt;
    char *sql = NULL;
    pglite_state state;

    if (out_result)
        *out_result = NULL;

    if (!handle)
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        return PGLITE_ERROR;
    }

    if (!pglite_begin_operation(NULL))
        return PGLITE_ERROR;

    if (!pglite_require_runtime_ready(NULL))
    {
        pglite_end_operation();
        return PGLITE_ERROR;
    }

    stmt = (pglite_stmt_internal *) handle;
    if (!stmt->connection ||
        stmt->generation != pglite_runtime_generation ||
        !pglite_conn_is_active(stmt->connection))
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        pglite_end_operation();
        return PGLITE_ERROR;
    }

    if (pglite_build_execute_sql(stmt, params, param_count, &sql) != PGLITE_SUCCESS)
    {
        pglite_end_operation();
        return PGLITE_ERROR;
    }

    state = pglite_run_sql_boundary_owned(stmt->connection, sql, out_result, NULL);
    pfree(sql);
    pglite_end_operation();
    return state;
}

PGLITE_API void
pglite_statement_close(pglite_statement *stmt_ptr)
{
    if (!stmt_ptr || !*stmt_ptr)
        return;

    if (!pglite_begin_operation(NULL))
        return;

    pglite_stmt_internal *stmt = *stmt_ptr;

    if (pglite_runtime_state == PGLITE_RUNTIME_READY &&
        stmt->generation == pglite_runtime_generation &&
        pglite_conn_is_active(stmt->connection))
    {
        StringInfoData buf;
        initStringInfo(&buf);
        appendStringInfo(&buf, "DEALLOCATE %s", quote_identifier(stmt->name));
        pglite_runtime_state = PGLITE_RUNTIME_EXECUTING;
        pglite_run_sql_with_hook(stmt->connection, buf.data, NULL, NULL);
        if (pglite_runtime_state != PGLITE_RUNTIME_BROKEN)
            pglite_runtime_state = PGLITE_RUNTIME_READY;
        pfree(buf.data);
    }

    if (stmt->name)
        pfree(stmt->name);
    pfree(stmt);
    *stmt_ptr = NULL;
    pglite_set_result_class(PGLITE_RESULT_SUCCESS);
    pglite_end_operation();
}

PGLITE_API pglite_state
pglite_query(pglite_connection conn, const char *sql, pglite_result *out_result)
{
    return pglite_query_ex(conn, sql, out_result, NULL);
}

PGLITE_API pglite_state
pglite_query_ex(pglite_connection conn, const char *sql, pglite_result *out_result,
                char **out_error)
{
    pglite_state state;

    if (out_error)
        *out_error = NULL;
    if (out_result)
        *out_result = NULL;

    if (!conn || !sql)
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        return PGLITE_ERROR;
    }

    if (!pglite_begin_operation(out_error))
        return PGLITE_ERROR;

    if (!pglite_require_runtime_ready(out_error))
    {
        pglite_end_operation();
        return PGLITE_ERROR;
    }

    if (!pglite_conn_is_active(conn))
    {
        pglite_set_result_class(PGLITE_RESULT_API_MISUSE);
        pglite_set_error(out_error, "connection handle is not active");
        pglite_end_operation();
        return PGLITE_ERROR;
    }

    state = pglite_run_sql_boundary_owned(conn, sql, out_result, out_error);
    pglite_end_operation();
    return state;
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

PGLITE_API const char *
pglite_result_command_tag(pglite_result handle)
{
    pglite_result_internal *result = (pglite_result_internal *) handle;
    return result ? result->command_tag : NULL;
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
