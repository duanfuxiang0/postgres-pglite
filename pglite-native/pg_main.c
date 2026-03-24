/*
 * pg_main.c - Native port of pg_main.c for libpglite.so
 *
 * Derived from the WASM entrypoint but stripped of the emscripten-specific
 * headers/macros so it can be built with a standard toolchain.
 */

/* For handling REVOKE exception in initdb. */
#if defined(__PGLITE__)
#define FIXME 1
#else
#define FIXME 0
#endif

#define PGL_MAIN
#define PGL_INITDB_MAIN
/* #define PGDEBUG_STARTUP */

#ifndef __EMSCRIPTEN__
#define EMSCRIPTEN_KEEPALIVE __attribute__((visibility("default")))
#endif

/* PostgreSQL headers */
#include "postgres.h"
#include "access/xlog.h"
#include "libpq/pqformat.h"
#include "miscadmin.h"
#include "pgstat.h"
#include "replication/walsender.h"
#include "storage/ipc.h"
#include "storage/proc.h"
#include "tcop/tcopprot.h"
#include "utils/guc.h"
#include "utils/memutils.h"
#include "utils/pg_locale.h"
#include "utils/timestamp.h"

/* System headers */
#include <errno.h>
#include <limits.h>
#include <setjmp.h>             /* setjmp/longjmp for exit handling */
#include <string.h>
#include <sys/stat.h>           /* mkdir */
#include <unistd.h>             /* chdir */

/* Local headers */
#include "../pglite/includes/pglite-native.h"
#include "pgl_os.h"

/* Global runtime state. */

int g_argc;
char **g_argv;
static char *g_argv_stable[2] = {NULL, NULL};
extern char **environ;

const char *PREFIX;
const char *PGDATA;
const char *PGUSER;

const char *progname;

volatile bool is_node = true;
volatile int pgl_idb_status;

/*
 * Backend starts manually after initdb.
 * TODO: log sync start failures and ask to repair/clean up db.
 */
volatile int async_restart = 1;

/* initdb status bits */
#define IDB_OK		0xFE
#define IDB_FAILED	0x01
#define IDB_CALLED	0x02
#define IDB_HASDB	0x04
#define IDB_HASUSER	0x08

extern bool IsPostmasterEnvironment;

#define help(name)

#define BREAKV(x) \
	do { \
		printf("BREAKV : %d\n", __LINE__); \
		return (x); \
	} while (0)
#define BREAK \
	do { \
		printf("BREAK : %d\n", __LINE__); \
		return; \
	} while (0)

extern int pgl_initdb_main(void);
extern void pg_proc_exit(int code);
extern int BootstrapModeMain(int, char **, int);

#if !defined(PGLITE_NATIVE_BUILD)
#define pglite_set_proc_exit_jump(target, code_slot) ((void) 0)
#define pglite_clear_proc_exit_jump() ((void) 0)
#endif


volatile bool send_ready_for_query = true;
volatile bool idle_in_transaction_timeout_enabled = false;
volatile bool idle_session_timeout_enabled = false;

#include "../../src/backend/tcop/postgres.c"

#include "pgl_mains.c"

#include "pgl_stubs.h"

#include "pgl_tools.h"

#include "pgl_initdb.c"

// pgl_interactive_one, heart of the async loop.
#include "./pgl_interactive_one.c"

#include "./pgl_capi.c"

/*
 * Ensure native startup/initdb are executed at most once per process.
 *
 * Even if callers accidentally invoke pgl_native_startup/pgl_native_initdb_if_needed
 * multiple times (e.g. mixing legacy and new APIs), we guard the heavy-weight
 * initialization here to avoid corrupting global backend state.
 */
static bool pgl_startup_called = false;
static int  pgl_startup_rc = 0;
static char pgl_startup_prefix[PATH_MAX] = {0};

static bool pgl_initdb_called = false;
static int  pgl_initdb_rc = 0;

static bool
pgl_native_debug_enabled(void)
{
	static int cached = -1;
	const char *value;

	if (cached >= 0)
		return cached != 0;

	value = getenv("PGLITE_DEBUG");
	if (value == NULL ||
		value[0] == '\0' ||
		strcmp(value, "0") == 0 ||
		pg_strcasecmp(value, "false") == 0 ||
		pg_strcasecmp(value, "off") == 0 ||
		pg_strcasecmp(value, "no") == 0)
		cached = 0;
	else
		cached = 1;

	return cached != 0;
}

static const char *
pgl_log_min_messages_setting(void)
{
	return pgl_native_debug_enabled() ?
		"log_min_messages=debug1" :
		"log_min_messages=fatal";
}

static void
pgl_reset_initdb_pipe_state(void)
{
	if (IDB_PIPE_FP != NULL)
	{
		fflush(IDB_PIPE_FP);
		fclose(IDB_PIPE_FP);
		IDB_PIPE_FP = NULL;
	}
	IDB_STAGE = 0;
}

static void
pgl_cleanup_initdb_pipe_files(void)
{
	pgl_reset_initdb_pipe_state();
	if (IDB_PIPE_BOOT[0] != '\0')
	{
		remove(IDB_PIPE_BOOT);
		IDB_PIPE_BOOT[0] = '\0';
	}
}

static bool
pgl_make_initdb_pipe_file(const char *dir, const char *prefix,
						  char *out_path, size_t out_len)
{
	char tmpl[PATH_MAX];
	int fd;
	int len;

	len = snprintf(tmpl, sizeof(tmpl), "%s/%s-XXXXXX", dir, prefix);
	if (len < 0 || (size_t) len >= sizeof(tmpl))
		return false;

	fd = mkstemp(tmpl);
	if (fd < 0)
		return false;
	close(fd);

	if (strlcpy(out_path, tmpl, out_len) >= out_len)
	{
		remove(tmpl);
		return false;
	}

	return true;
}

static bool
pgl_prepare_initdb_pipe_files(void)
{
	char pipe_dir[PATH_MAX];
	const char *prefix = getenv("PREFIX");
	int len;

	pgl_reset_initdb_pipe_state();
	if (IDB_PIPE_BOOT[0] != '\0')
		remove(IDB_PIPE_BOOT);
	if (IDB_PIPE_SINGLE[0] != '\0')
		remove(IDB_PIPE_SINGLE);
	IDB_PIPE_BOOT[0] = '\0';
	IDB_PIPE_SINGLE[0] = '\0';

	if (prefix && prefix[0])
	{
		len = snprintf(pipe_dir, sizeof(pipe_dir), "%s/tmp", prefix);
		if (len >= 0 && (size_t) len < sizeof(pipe_dir))
		{
			if (mkdir(pipe_dir, 0700) == 0 || errno == EEXIST)
				goto have_dir;
		}
	}

	if (strlcpy(pipe_dir, "/tmp", sizeof(pipe_dir)) >= sizeof(pipe_dir))
		return false;

have_dir:
	if (!pgl_make_initdb_pipe_file(pipe_dir, "pglite-initdb-boot",
								   IDB_PIPE_BOOT, sizeof(IDB_PIPE_BOOT)))
		return false;

	if (!pgl_make_initdb_pipe_file(pipe_dir, "pglite-initdb-single",
								   IDB_PIPE_SINGLE, sizeof(IDB_PIPE_SINGLE)))
	{
		remove(IDB_PIPE_BOOT);
		IDB_PIPE_BOOT[0] = '\0';
		return false;
	}

	return true;
}

extern int pgl_run_single_user_session(int single_argc, char *single_argv[],
                                       const char *username, FILE *stream,
                                       bool close_stream);

static void
pgl_log_native_banner(void) {
    static bool printed = false;

    if (!pgl_native_debug_enabled())
        return;

    if (printed) {
        return;
    }
    printed = true;
    fprintf(stderr,
            "[pglite-native] Using pg_main.c (built %s %s)\n",
            __DATE__, __TIME__);
}

void
main_post() {
    PDEBUG("# 280: main_post()");
    /*
     * Fire up essential subsystems: error and memory management
     *
     * Code after this point is allowed to use elog/ereport, though
     * localization of messages may not work right away, and messages won't go
     * anywhere but stderr until GUC settings get loaded.
     */
    MemoryContextInit();

    /*
     * Set up locale information
     */
    set_pglocale_pgservice(g_argv[0], PG_TEXTDOMAIN("postgres"));

    /*
     * In the postmaster, absorb the environment values for LC_COLLATE and
     * LC_CTYPE.  Individual backends will change these later to settings
     * taken from pg_database, but the postmaster cannot do that.  If we leave
     * these set to "C" then message localization might not work well in the
     * postmaster.
     */
    init_locale("LC_COLLATE", LC_COLLATE, "");
    init_locale("LC_CTYPE", LC_CTYPE, "");

    /*
     * LC_MESSAGES will get set later during GUC option processing, but we set
     * it here to allow startup error messages to be localized.
     */
#ifdef LC_MESSAGES
    init_locale("LC_MESSAGES", LC_MESSAGES, "");
#endif

    /*
     * We keep these set to "C" always, except transiently in pg_locale.c; see
     * that file for explanations.
     */
    init_locale("LC_MONETARY", LC_MONETARY, "C");
    init_locale("LC_NUMERIC", LC_NUMERIC, "C");
    init_locale("LC_TIME", LC_TIME, "C");

    /*
     * Now that we have absorbed as much as we wish to from the locale
     * environment, remove any LC_ALL setting, so that the environment
     * variables installed by pg_perm_setlocale have force.
     */
    unsetenv("LC_ALL");
}                               // main_post

void pgl_backend() {
#if PGDEBUG
    print_bits(sizeof(pgl_idb_status), &pgl_idb_status);
#endif
    if (!(pgl_idb_status & IDB_CALLED)) {
        if (pgl_native_debug_enabled())
            puts("# 336: initdb must be called before starting/resuming backend");
        //abort();
    }

	if (async_restart) {
// old 487

#if PGDEBUG
		fprintf(stdout, "\n\n\n\n"
                "=========================== BACKEND ====================================\n"
                "# 346: FIXME: restarting in single mode after initdb with user '%s' instead of %s\n", PGUSER, getenv("PGUSER"));
        // main_post();
#endif
		/*
		 * Bootstrap/initdb paths may leave exit callbacks registered; reset
		 * them before entering the long-lived single-user session.
		 */
		on_exit_reset();

		setenv("PGUSER", PGUSER, 1);
		char *single_argv[] = {
			(char *)(WASM_PREFIX "/bin/postgres"),
            "--single",
            "-B", "16", "-S", "512", "-f", "siobtnmh",
            "-D", (char *)PGDATA,
            "-F", "-O", "-j",
            "-c", (char *)pgl_log_min_messages_setting(),
            (char *)WASM_PGOPTS,
            "template1",
            NULL
        };
        int single_argc = sizeof(single_argv) / sizeof(char *) - 1;
        optind = 1;
        RePostgresSingleUserMain(single_argc, single_argv, PGUSER);
//        AsyncPostgresSingleUserMain(single_argc, single_argv, PGUSER, async_restart);
        PDEBUG("# 365: initdb faking shutdown to complete WAL/OID states in single mode");

        goto backend_started;

    }

    main_post();

    char *single_argv[] = {
        g_argv[0],
        "--single",
        "-B", "16", "-S", "512", "-f", "siobtnmh",
        "-D", (char *)PGDATA,
        "-F", "-O", "-j",
        "-c", (char *)pgl_log_min_messages_setting(),
        (char *)WASM_PGOPTS,
        getenv("PGDATABASE"),
        NULL
    };
    int single_argc = sizeof(single_argv) / sizeof(char *) - 1;
    optind = 1;
#if PGDEBUG
    fprintf(stdout, "\n\n\n# 387: resuming db with user '%s' instead of %s\n", PGUSER, getenv("PGUSER"));
#endif
    setenv("PGUSER", PGUSER, 1);



    AsyncPostgresSingleUserMain(single_argc, single_argv, PGUSER, async_restart);


  backend_started:;
    IsPostmasterEnvironment = true;
    if (TransamVariables->nextOid < ((Oid) FirstNormalObjectId)) {
        /* IsPostmasterEnvironment is now true
           these will be executed when required in varsup.c/GetNewObjectId
           TransamVariables->nextOid = FirstNormalObjectId;
           TransamVariables->oidCount = 0;
         */
#if PGDEBUG
        puts("# 403: initdb done, oid base too low but OID range will be set because IsPostmasterEnvironment");
#endif
    }
}

// Native-specific: catch backend proc_exit paths in initdb flow.
static sigjmp_buf initdb_exit_jmp;
static volatile int initdb_exit_code = 0;

int EMSCRIPTEN_KEEPALIVE pgl_initdb() {
    PDEBUG("# 412: pg_initdb()");
    optind = 1;
    pgl_idb_status |= IDB_FAILED;
    bool initdb_failed = false;

    if (!chdir(PGDATA)) {
        if (access("PG_VERSION", F_OK) == 0) {
            if (chdir("/") != 0) {
                perror("chdir");
            }

            pgl_idb_status |= IDB_HASDB;

            /* assume auth success for now */
            pgl_idb_status |= IDB_HASUSER;
#if PGDEBUG
            fprintf(stdout, "# 427: pg_initdb: db exists at : %s TODO: test for db name : %s \n", PGDATA, getenv("PGDATABASE"));
#endif // PGDEBUG

            async_restart = 0;
            goto initdb_done;
        }
        if (chdir("/") != 0) {
            perror("chdir");
        }
#if PGDEBUG
        fprintf(stderr, "# 435: pg_initdb no db found at : %s\n", PGDATA);
#endif // PGDEBUG
    } else {
#if PGDEBUG
        fprintf(stderr, "# 439: pg_initdb db folder not found at : %s\n", PGDATA);
#endif // PGDEBUG
	}

	if (!pgl_prepare_initdb_pipe_files())
	{
		fprintf(stderr,
				"[pglite-native] ERROR: failed to create secure initdb pipe files\n");
		initdb_failed = true;
		goto initdb_done;
	}

	// Native initdb implementation with valgrind tracing
	if (pgl_native_debug_enabled())
		fprintf(stderr, "# INFO: Running real pgl_initdb()\n");
    
    // Set up exit handler for pgl_initdb_main
    pglite_set_proc_exit_jump(&initdb_exit_jmp, &initdb_exit_code);
    if (sigsetjmp(initdb_exit_jmp, 1) == 0) {
        pgl_initdb_main();
    } else {
        // Returned from pg_proc_exit via longjmp
        if (pgl_native_debug_enabled())
            fprintf(stderr, "# INFO: pg_proc_exit(%d) caught during initdb\n",
                    (int)initdb_exit_code);
        if (initdb_exit_code != 0 && initdb_exit_code != 66)
            initdb_failed = true;
    }
    pglite_clear_proc_exit_jump();

#if PGDEBUG
    fprintf(stderr, "\n\n# 444: " __FILE__ "pgl_initdb_main done\n");
#endif // PGDEBUG
    PDEBUG("# 448:" __FILE__);
    
    /* save stdin and use previous initdb output to feed boot mode */
    if (!initdb_failed) {
        pglite_set_proc_exit_jump(&initdb_exit_jmp, &initdb_exit_code);
        if (sigsetjmp(initdb_exit_jmp, 1) == 0) {
            PDEBUG("# 450: restarting in boot mode for initdb");
            if (freopen(IDB_PIPE_BOOT, "r", stdin) == NULL) {
                fprintf(stderr, "Failed to reopen stdin\n");
            }

            char *boot_argv[] = {
                g_argv[0],
                "--boot",
                "-D", (char *)PGDATA,
                "-c", (char *)pgl_log_min_messages_setting(),
                (char *)WASM_PGOPTS,
                "-X", "1048576",
                NULL
            };
            int boot_argc = sizeof(boot_argv) / sizeof(char *) - 1;

			set_pglocale_pgservice(boot_argv[0], PG_TEXTDOMAIN("initdb"));

			optind = 1;
			BootstrapModeMain(boot_argc, boot_argv, false);
			fclose(stdin);
			PDEBUG("# 479: initdb faking shutdown to complete WAL/OID states");
			pgl_idb_status |= IDB_HASDB;
			pgl_idb_status |= IDB_HASUSER;
        } else {
            // Returned from pg_proc_exit in bootstrap mode
            if (pgl_native_debug_enabled())
                fprintf(stderr, "# INFO: Bootstrap pg_proc_exit(%d) caught\n",
                        (int)initdb_exit_code);
            if (initdb_exit_code == 0 || initdb_exit_code == 66) {
                pgl_idb_status |= IDB_HASDB;
                pgl_idb_status |= IDB_HASUSER;
            } else {
                initdb_failed = true;
            }
        }
        pglite_clear_proc_exit_jump();
    }

    if (initdb_failed)
        goto initdb_done;

    /* use previous initdb output to feed single mode */

    /* or resume a previous db */
    //IsPostmasterEnvironment = true;
    if (TransamVariables->nextOid < ((Oid) FirstNormalObjectId)) {
#if PGDEBUG
        puts("# 482: warning oid base too low, will need to set OID range after initdb(bootstrap/single)");
#endif
    }

    async_restart = 1;
  initdb_done:;
	pgl_idb_status |= IDB_CALLED;
	pgl_cleanup_initdb_pipe_files();

	if (initdb_failed) {
		pgl_idb_status |= IDB_FAILED;
    } else if (optind > 0) {
        /* RESET getopt */
        optind = 1;
        /* we did not fail, clear the default failed state */
        pgl_idb_status &= IDB_OK;
    } else {
        PDEBUG("# 524: exiting on initdb-single error");
        // TODO raise js exception
    }
    if ((pgl_idb_status & IDB_FAILED) != 0)
        return -1;
    return pgl_idb_status;
}                          // pgl_initdb



/*
    PGDATESTYLE
    TZ
    PG_SHMEM_ADDR

    PGCTLTIMEOUT
    PG_TEST_USE_UNIX_SOCKETS
    INITDB_TEMPLATE
    PSQL_HISTORY
    TMPDIR
    PGOPTIONS
*/

 int EMSCRIPTEN_KEEPALIVE pgl_startup(int argc, char **argv) {
    int exit_code = 0;
     
	// get default or set default if not set
	PREFIX = setdefault("PREFIX", WASM_PREFIX);
	argv[0] = strcat_alloc(PREFIX, "/bin/postgres");
	if (argv[0] == NULL)
		return -1;

    mkdirp("/tmp");
    mkdirp(PREFIX);

    // postgres does not know where to find the server configuration file.
    // also we store the fake locale file there.
    // postgres.js:1605 You must specify the --config-file or -D invocation option or set the PGDATA environment variable.

    /* enforce ? */
    setenv("PGSYSCONFDIR", PREFIX, 1);

    /* defaults with possible user setup */
    PGUSER = setdefault("PGUSER", WASM_USERNAME);

    /* temp override for inidb */
    setenv("PGUSER", WASM_USERNAME, 1);

	if (!strconcat_s(tmpstr, sizeof(tmpstr), PREFIX, "/base"))
		return -1;
	PGDATA = setdefault("PGDATA", tmpstr);


#if PGDEBUG
    puts("# ============= env dump ==================");
    for (char **env = environ; *env != 0; env++) {
        char *drefp = *env;
        printf("# %s\n", drefp);
    }
    puts("# =========================================");
#endif
#if PGDEBUG
     printf("# 550: argv0 (%s) PGUSER=%s PGDATA=%s\n PGDATABASE=%s",
            argv[0], PGUSER, PGDATA, getenv("PGDATABASE")));
#endif
    progname = get_progname(argv[0]);
    g_argv_stable[0] = argv[0];
    g_argv = g_argv_stable;
    g_argc = 1;

    return exit_code;
}

static const char *
pgl_resolve_dbname(const char *dbname) {
    if (dbname && dbname[0])
        return dbname;
    const char *env_db = getenv("PGDATABASE");
    if (env_db && env_db[0])
        return env_db;
    return "template1";
}

static const char *
pgl_resolve_username(const char *username) {
    if (username && username[0])
        return username;
    const char *env_user = getenv("PGUSER");
    if (env_user && env_user[0])
        return env_user;
    return "postgres";
}

static char *
pgl_resolve_datadir(void) {
    if (PGDATA && PGDATA[0])
        return (char *)PGDATA;
    const char *env_dir = getenv("PGDATA");
    if (env_dir && env_dir[0])
        return (char *)env_dir;
    return (char *)(WASM_PREFIX "/base");
}

static char *
pgl_resolve_progname(void) {
    if (g_argv && g_argv[0])
        return g_argv[0];
    return (char *)(WASM_PREFIX "/bin/postgres");
}

static int
pgl_run_single_user_from_stream(FILE *stream, const char *dbname,
                                const char *username, bool close_stream) {
    if (stream == NULL)
        return -1;

    const char *target_db = pgl_resolve_dbname(dbname);
    const char *target_user = pgl_resolve_username(username);
    char *data_dir = pgl_resolve_datadir();

	char *single_argv[] = {
		pgl_resolve_progname(),
		"--single",
		"-B", "16", "-S", "512", "-f", "siobtnmh",
		"-D", data_dir,
		"-F", "-O", "-j",
		"-c", (char *)pgl_log_min_messages_setting(),
		(char *)WASM_PGOPTS,
		/*
		 * Runtime query path must keep ERROR recoverable; bootstrap/initdb
		 * can still use ExitOnAnyError semantics via their own argv paths.
		 */
		"-c", "exit_on_error=false",
		"-c", "search_path=public,pg_catalog",
		(char *)target_db,
		NULL
	};
    int single_argc = (int)(sizeof(single_argv) / sizeof(char *)) - 1;

    return pgl_run_single_user_session(single_argc, single_argv,
                                       target_user, stream, close_stream);
}

int EMSCRIPTEN_KEEPALIVE
pgl_native_startup(const char *prefix, const char *dbname) {
    char pref_buf[PATH_MAX];
    char data_buf[PATH_MAX];

    pgl_log_native_banner();

    /*
     * If startup was already performed in this process, do not re-run it.
     * Repeated startup attempts are dangerous for PostgreSQL global state.
     */
    if (pgl_startup_called) {
        /* If a different prefix is requested later, treat it as an error. */
        if (prefix && prefix[0] &&
            strncmp(pgl_startup_prefix, prefix, sizeof(pgl_startup_prefix)) != 0) {
            fprintf(stderr,
                    "[pglite-native] ERROR: pgl_native_startup already called "
                    "with prefix \"%s\", cannot restart with \"%s\"\n",
                    pgl_startup_prefix, prefix);
            return -1;
        }
        return pgl_startup_rc;
    }

    if (prefix && prefix[0]) {
        /* Remember the prefix used for this process. */
        strlcpy(pgl_startup_prefix, prefix, sizeof(pgl_startup_prefix));

        snprintf(pref_buf, sizeof(pref_buf), "%s", prefix);
        setenv("PREFIX", pref_buf, 1);
        setenv("PGSYSCONFDIR", pref_buf, 1);
        snprintf(data_buf, sizeof(data_buf), "%s/base", pref_buf);
        setenv("PGDATA", data_buf, 1);
    }

    if (dbname && dbname[0])
        setenv("PGDATABASE", dbname, 1);

    char *argv[] = { "pglite-native", NULL };
    pgl_startup_rc = pgl_startup(1, argv);
    pgl_startup_called = true;
    return pgl_startup_rc;
}

int EMSCRIPTEN_KEEPALIVE
pgl_native_initdb_if_needed(void) {
    /*
     * Only run initdb once per process. pgl_initdb() contains complex control
     * flow (setjmp/longjmp, globals). Re-entering it is not supported and can
     * easily corrupt backend global state.
     */
    if (pgl_initdb_called)
        return pgl_initdb_rc;

    pgl_initdb_called = true;
    pgl_initdb_rc = pgl_initdb();
    return pgl_initdb_rc;
}

int EMSCRIPTEN_KEEPALIVE
pgl_native_start_backend(const char *dbname) {
    const char *target_db = pgl_resolve_dbname(dbname);
    setenv("PGDATABASE", target_db, 1);
    pgl_backend();
    return 0;
}

int EMSCRIPTEN_KEEPALIVE
pgl_run_sql_stream(FILE *stream, const char *dbname, const char *username) {
    return pgl_run_single_user_from_stream(stream, dbname, username, false);
}

int EMSCRIPTEN_KEEPALIVE
pgl_run_sql_file(const char *path, const char *dbname, const char *username) {
    if (path == NULL)
        return -1;
    FILE *fp = fopen(path, "r");
    if (!fp)
        return -1;
    return pgl_run_single_user_from_stream(fp, dbname, username, true);
}

int EMSCRIPTEN_KEEPALIVE
pgl_native_run_sql_file(const char *path, const char *dbname, const char *username)
{
    return pgl_run_sql_file(path, dbname, username);
}

int EMSCRIPTEN_KEEPALIVE pgl_closed(void) {
    /* Native builds do not yet maintain fine-grained state.
     * For now, report closed when initdb has finished and no async restart pending.
     */
    return (pgl_idb_status & IDB_CALLED) ? 0 : 1;
}
