#include "test_util.h"

#include "pglite.h"

static void
assert_rejected(pglite_connection conn, const char *sql, const char *label)
{
	pglite_result result = NULL;
	char *err = NULL;

	tu_assert(pglite_query_ex(conn, sql, &result, &err) == PGLITE_ERROR, label);
	tu_assert(result == NULL, "unsupported timeout GUC must not return result");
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
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "contract-timeout-guc") == 0,
			  "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn) == PGLITE_SUCCESS, "pglite_connect");

	/*
	 * RFC 0005:
	 * unsupported timeout family 必须显式拒绝，不能 silent accept。
	 */
	assert_rejected(conn,
					"SET transaction_timeout='50ms';",
					"transaction_timeout must be explicit unsupported");
	assert_rejected(conn,
					"SET idle_in_transaction_session_timeout='50ms';",
					"idle_in_transaction_session_timeout must be explicit unsupported");
	assert_rejected(conn,
					"SET idle_session_timeout='50ms';",
					"idle_session_timeout must be explicit unsupported");
	assert_rejected(conn,
					"SET client_connection_check_interval='50ms';",
					"client_connection_check_interval must be explicit unsupported");

	pglite_disconnect(&conn);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}
