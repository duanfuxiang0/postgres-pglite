#define _GNU_SOURCE

#include "test_util.h"

#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef int (*pgl_native_startup_fn)(const char *prefix, const char *dbname);
typedef int (*pgl_native_initdb_if_needed_fn)(void);
typedef int (*pgl_run_sql_file_fn)(const char *path, const char *dbname, const char *username);

static void *
sym(void *handle, const char *name)
{
	void *ptr = dlsym(handle, name);
	if (!ptr)
	{
		fprintf(stderr, "FAIL: missing symbol %s: %s\n", name, dlerror());
		_exit(1);
	}
	return ptr;
}

int
main(void)
{
	char prefix[512];
	char sql_path[512];
	const char *dist_dir = tu_dist_dir();
	char so_path[PATH_MAX];
	void *handle;
	pgl_native_startup_fn startup;
	pgl_native_initdb_if_needed_fn initdb;
	pgl_run_sql_file_fn run_sql_file;

	tu_assert(tu_ensure_dynshmem_dir() == 0, "ensure /tmp/pglite");
	tu_assert(tu_make_temp_prefix(prefix, sizeof(prefix), "identity") == 0, "mkdtemp prefix");
	tu_assert(tu_prepare_prefix(prefix, dist_dir) == 0, "prepare prefix");

	snprintf(so_path, sizeof(so_path), "%s/lib/pglite.so", dist_dir);

	/* Match native-example behavior: preload dependencies for this build. */
	dlopen("libxml2.so.2", RTLD_NOW | RTLD_GLOBAL);
	dlopen("libxslt.so.1", RTLD_NOW | RTLD_GLOBAL);
	dlopen("libz.so.1", RTLD_NOW | RTLD_GLOBAL);

	handle = dlopen(so_path, RTLD_NOW | RTLD_GLOBAL);
	tu_assert(handle != NULL, "dlopen pglite.so");

	startup = (pgl_native_startup_fn) sym(handle, "pgl_native_startup");
	initdb = (pgl_native_initdb_if_needed_fn) sym(handle, "pgl_native_initdb_if_needed");
	run_sql_file = (pgl_run_sql_file_fn) sym(handle, "pgl_run_sql_file");

	setenv("PREFIX", prefix, 1);
	{
		char base_dir[512];
		snprintf(base_dir, sizeof(base_dir), "%s/base", prefix);
		setenv("PGDATA", base_dir, 1);
	}
	setenv("PGUSER", "postgres", 1);
	setenv("PGDATABASE", "template1", 1);
	setenv("PGCLIENTENCODING", "UTF8", 1);
	setenv("LC_ALL", "C", 1);
	setenv("PGSYSCONFDIR", prefix, 1);

	snprintf(sql_path, sizeof(sql_path), "%s/identity.sql", prefix);
	tu_assert(tu_write_file(sql_path, "SELECT current_database();\n") == 0, "write sql file");

	tu_assert(startup(prefix, "template1") == 0, "pgl_native_startup");
	tu_assert(initdb() >= 0, "pgl_native_initdb_if_needed");

	tu_assert(run_sql_file(sql_path, "template1", "postgres") == 0, "first run_sql_file");

	/* Second call must not silently switch db/user. */
	tu_assert(run_sql_file(sql_path, "postgres", "postgres") != 0,
			  "second run_sql_file should fail on db mismatch");

	dlclose(handle);
	tu_rm_rf(prefix);
	return 0;
}
