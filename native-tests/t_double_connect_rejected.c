#include "test_util.h"

#include "pglite.h"

int
main(void)
{
	char prefix[PATH_MAX];
	const char *dist_dir = tu_dist_dir();
	pglite_database db = NULL;
	pglite_connection conn1 = NULL;
	pglite_connection conn2 = NULL;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "doubleconn") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	tu_assert(pglite_open(prefix, &db) == PGLITE_SUCCESS, "pglite_open");
	tu_assert(pglite_connect(db, &conn1) == PGLITE_SUCCESS, "first connect");
	tu_assert(pglite_connect(db, &conn2) == PGLITE_ERROR, "second connect rejected");

	pglite_disconnect(&conn1);
	tu_assert(pglite_connect(db, &conn2) == PGLITE_SUCCESS, "connect succeeds after disconnect");

	pglite_disconnect(&conn2);
	pglite_close(&db);
	tu_rm_rf(prefix);
	return 0;
}
