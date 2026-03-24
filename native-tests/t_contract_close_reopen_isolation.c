#include "test_util.h"

#include <stdio.h>
#include <string.h>

#include "pglite.h"

static bool
text_equals(pglite_result result, const char *expected)
{
	const char *value;

	if (!result || pglite_result_row_count(result) < 1 ||
		pglite_result_column_count(result) < 1)
		return false;

	if (pglite_value_is_null(result, 0, 0))
		return expected == NULL;

	value = pglite_value_text(result, 0, 0);
	if (expected == NULL)
		return false;
	return value != NULL && strcmp(value, expected) == 0;
}

static pglite_state
run_sql(pglite_connection conn, const char *sql, pglite_result *out_result, char **out_error)
{
	if (out_result)
		*out_result = NULL;
	if (out_error)
		*out_error = NULL;

	return pglite_query_ex(conn, sql, out_result, out_error);
}

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn = NULL;
	pglite_result result = NULL;
	char *err = NULL;
	pglite_state st;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "contract-close-reopen") == 0,
			  "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	/*
	 * RFC 0004 / RFC 0008:
	 * close() 后 reopen 必须进入新 generation，不得泄漏 TEMP/GUC session state。
	 */
	tu_assert(run_sql(conn, "CREATE TEMP TABLE leak_temp(x int);", &result, &err) == PGLITE_SUCCESS,
			  "create temp table");
	pglite_destroy_result(&result);
	tu_assert(run_sql(conn, "SET application_name='leaked';", &result, &err) == PGLITE_SUCCESS,
			  "set application_name");
	pglite_destroy_result(&result);

	pglite_disconnect(&conn);
	pglite_close(&db);

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "reopen same prefix");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "reconnect after reopen");

	st = run_sql(conn,
				 "SELECT to_regclass('pg_temp.leak_temp') IS NOT NULL::bool::text;",
				 &result,
				 &err);
	tu_assert(st == PGLITE_SUCCESS && text_equals(result, "false"),
			  "temp table must not leak across close/open");
	if (result)
		pglite_destroy_result(&result);
	if (err)
	{
		pglite_free_error(err);
		err = NULL;
	}

	st = run_sql(conn, "SHOW application_name;", &result, &err);
	tu_assert(st == PGLITE_SUCCESS && !text_equals(result, "leaked"),
			  "session GUC must not leak across close/open");
	if (result)
		pglite_destroy_result(&result);
	if (err)
	{
		pglite_free_error(err);
		err = NULL;
	}

	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}
