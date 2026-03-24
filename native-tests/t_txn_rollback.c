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

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "txn") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	tu_assert(pglite_exec(conn,
						  "DROP TABLE IF EXISTS t_txn;"
						  "CREATE TABLE t_txn (id INT);",
						  NULL, NULL, NULL) == PGLITE_SUCCESS,
			  "create table");

	tu_assert(pglite_exec(conn,
						  "BEGIN;"
						  "INSERT INTO t_txn VALUES (1), (2);"
						  "ROLLBACK;",
						  NULL, NULL, NULL) == PGLITE_SUCCESS,
			  "rollback transaction");

	tu_assert(pglite_query(conn, "SELECT count(*) FROM t_txn;", &r) == PGLITE_SUCCESS,
			  "count");
	tu_assert(pglite_result_row_count(r) == 1, "one row");
	tu_assert(pglite_result_column_count(r) == 1, "one col");
	tu_assert(strcmp(pglite_value_text(r, 0, 0), "0") == 0, "count == 0");

	pglite_destroy_result(&r);
	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}

