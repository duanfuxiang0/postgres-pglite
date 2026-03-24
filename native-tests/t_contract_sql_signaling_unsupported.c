#include "test_util.h"

#include "pglite.h"

static void
assert_unsupported(pglite_connection conn, const char *sql, const char *label)
{
	pglite_result result = NULL;
	char *err = NULL;

	tu_assert(pglite_query_ex(conn, sql, &result, &err) == PGLITE_ERROR, label);
	tu_assert(result == NULL, "unsupported signaling call must not return result");
	if (err)
		pglite_free_error(err);
}

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "contract-sql-signal") == 0,
			  "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	/*
	 * RFC 0005 / RFC 0006:
	 * SQL backend signaling 在 embedded 单 backend contract 下必须显式 unsupported。
	 */
	assert_unsupported(conn,
					   "SELECT pg_cancel_backend(pg_backend_pid());",
					   "pg_cancel_backend must be explicit unsupported");
	assert_unsupported(conn,
					   "SELECT pg_terminate_backend(pg_backend_pid(), 0);",
					   "pg_terminate_backend must be explicit unsupported");

	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}
