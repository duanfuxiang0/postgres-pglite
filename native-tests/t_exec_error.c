#include "test_util.h"

#include <stdio.h>
#include <string.h>

#include "pglite.h"

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn = NULL;
	pglite_result r = NULL;
	char *err = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "execerr") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	tu_assert(pglite_exec(conn, "SEL ECT 1;", NULL, NULL, &err) == PGLITE_ERROR, "expect syntax error");
	tu_assert(err != NULL && *err, "out_error set");
	tu_assert(strstr(err, "syntax") || strstr(err, "SEL") || strstr(err, "parse"),
			  "out_error contains hint");
	pglite_free_error(err);
	err = NULL;

	tu_assert(pglite_query(conn, "SELECT 1;", &r) == PGLITE_SUCCESS,
			  "query succeeds after syntax error");
	tu_assert(r != NULL, "result returned");
	tu_assert(pglite_result_row_count(r) == 1, "one row");
	tu_assert(strcmp(pglite_value_text(r, 0, 0), "1") == 0, "value == 1");
	pglite_destroy_result(&r);

	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}
