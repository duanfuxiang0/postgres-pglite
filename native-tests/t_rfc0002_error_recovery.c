#include "test_util.h"

#include <string.h>

#include "pglite.h"

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn = NULL;
	pglite_result result = NULL;
	char *err = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "rfc0002-err") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	/*
	 * RFC 0002 AC #1: a regular ERROR must surface as operation error and
	 * runtime should remain queryable afterwards.
	 */
	tu_assert(pglite_exec(conn, "SEL ECT 1;", NULL, NULL, &err) == PGLITE_ERROR,
			  "syntax error returns PGLITE_ERROR");
	tu_assert(err != NULL && *err != '\0', "out_error set");
	pglite_free_error(err);
	err = NULL;

	tu_assert(pglite_query(conn, "SELECT 1;", &result) == PGLITE_SUCCESS,
			  "query succeeds after ERROR");
	tu_assert(result != NULL, "result returned");
	tu_assert(pglite_result_row_count(result) == 1, "row_count == 1");
	tu_assert(strcmp(pglite_value_text(result, 0, 0), "1") == 0, "value == 1");

	pglite_destroy_result(&result);
	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}
