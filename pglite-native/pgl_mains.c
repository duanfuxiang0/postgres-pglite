#include <setjmp.h>

#ifdef PGLITE_NATIVE_BUILD
#include "pglite/result_hook.h"
#endif

volatile int sf_connected = 0;
FILE * single_mode_feed = NULL;
volatile bool inloop = false;
volatile sigjmp_buf local_sigjmp_buf;
bool repl = false;

int pgl_run_single_user_session(int single_argc, char *single_argv[],
                                const char *username, FILE *stream,
                                bool close_stream);
void main_post(void);

void pgl_shutdown() {
    PDEBUG("# 11:" __FILE__": pgl_shutdown");
    proc_exit(66);
}

#if FIXME
extern bool startswith(const char *str, const char *prefix);
#endif

static int
pgl_process_sql_stream(FILE *stream) {
	int			firstchar = 0;
	int			c = 0;				/* character read from getc() */
	StringInfoData input_message;
	StringInfoData *inBuf;
    int sql_line = 1;
    bool sql_skip = false;
	/*
	 * At top of loop, reset extended-query-message flag, so that any
	 * errors encountered in "idle" state don't provoke skip.
	 */
	doing_extended_query_message = false;

	/*
	 * Release storage left over from prior query cycle, and create a new
	 * query input buffer in the cleared MessageContext.
	 */
	MemoryContextSwitchTo(MessageContext);
	MemoryContextReset(MessageContext);

	initStringInfo(&input_message);
    inBuf = &input_message;
	DoingCommandRead = true;

    while (c!=EOF) {
    	resetStringInfo(inBuf);
	    while ((c = getc(stream)) != EOF) {
		    if (c == '\n')
		    {
                sql_line++;
			    if (UseSemiNewlineNewline)
			    {
				    /*
				        * In -j mode, semicolon followed by two newlines ends the
				        * command; otherwise treat newline as regular character.
				        */
				    if (inBuf->len > 1 &&
					    inBuf->data[inBuf->len - 1] == '\n' &&
					    inBuf->data[inBuf->len - 2] == ';')
				    {
					    /* might as well drop the second newline */
					    break;
				    }
			    }
			    else
			    {
				    /*
				        * In plain mode, newline ends the command unless preceded by
				        * backslash.
				        */
				    if (inBuf->len > 0 &&
					    inBuf->data[inBuf->len - 1] == '\\')
				    {
					    /* discard backslash from inBuf */
					    inBuf->data[--inBuf->len] = '\0';
					    /* discard newline too */
					    continue;
				    }
				    else
				    {
					    /* keep the newline character, but end the command */
					    appendStringInfoChar(inBuf, '\n');
					    break;
				    }
			    }
		    }

		    /* Not newline, or newline treated as regular character */
		    appendStringInfoChar(inBuf, (char) c);
        }


        if (c == EOF && inBuf->len == 0)
            return 0;

        /* Add '\0' to make it look the same as message case. */
        appendStringInfoChar(inBuf, (char) '\0');
        firstchar = 'Q';
#if FIXME
#warning "FIXME: REVOKE ALL ON pg_largeobject FROM PUBLIC;"
#warning "FIXME: REVOKE CREATE,TEMPORARY ON DATABASE template1 FROM public;"
    sql_skip |= startswith(inBuf->data , "REVOKE ALL ON pg_largeobject FROM PUBLIC;");
    sql_skip |= startswith(inBuf->data , "REVOKE CREATE,TEMPORARY ON DATABASE template1 FROM public;");
    if (sql_skip) {
        fprintf(stdout, "# 106: SKIPPED: %d: %s\n", sql_line, inBuf->data);
        sql_skip = false;
        continue;
    } else {
        // fprintf(stderr, "%d: %s\n", sql_line, inBuf->data);
    }
#endif
// ???
	        if (ignore_till_sync && firstchar != EOF)
	            continue;

	        #include "pg_proto.c"
	    }
    PDEBUG("# 115: interactive_file: end");
    return 0;
}

void interactive_file() {
    if (single_mode_feed == NULL)
        return;
    pgl_process_sql_stream(single_mode_feed);
}

static const char *
pgl_single_argv_dbname(int single_argc, char *single_argv[])
{
    if (single_argc <= 0 || single_argv == NULL)
        return "";

	if (single_argv[single_argc - 1] == NULL)
		return "";

	return single_argv[single_argc - 1];
}

static void
pgl_single_session_cleanup(FILE *prev_feed, FILE *feed, bool should_close,
						   bool jump_installed)
{
	single_mode_feed = prev_feed;
	if (should_close && feed != NULL)
		fclose(feed);
	if (jump_installed)
		pglite_clear_proc_exit_jump();
}

void
RePostgresSingleUserMain(int single_argc, char *single_argv[], const char *username)
{
    (void) pgl_run_single_user_session(single_argc, single_argv, username, NULL, true);
}

static int
pgl_run_single_user_session_internal(int single_argc, char *single_argv[],
                                     const char *username, FILE *stream,
                                     bool close_stream)
{
    /* One stand-alone backend per process; re-entering initialization is unsafe. */
    static bool single_session_initialized = false;
    static bool single_session_identity_locked = false;
    static char locked_dbname[NAMEDATALEN] = {0};
    static char locked_username[NAMEDATALEN] = {0};
    volatile int proc_exit_code = 0;
    sigjmp_buf proc_exit_jmp;
	bool jump_installed = false;
	const char *requested_dbname = pgl_single_argv_dbname(single_argc, single_argv);
	const char *requested_username = (username && username[0]) ? username : "";
	bool from_default_pipe = (stream == NULL);
	bool prev_allow_system_table_mods = false;

	FILE *feed = stream;
	bool should_close = close_stream;
	FILE *prev_feed = single_mode_feed;

    if (feed == NULL)
    {
        feed = fopen(IDB_PIPE_SINGLE, "r");
        should_close = true;
    }

    if (feed == NULL)
    {
        ereport(ERROR,
                (errcode(ERRCODE_INTERNAL_ERROR),
                 errmsg("failed to open single-user SQL feed")));
        return -1;
    }

    pglite_set_proc_exit_jump(&proc_exit_jmp, &proc_exit_code);
    jump_installed = true;
	if (sigsetjmp(proc_exit_jmp, 1) != 0)
	{
		pgl_single_session_cleanup(prev_feed, feed, should_close, jump_installed);
		jump_installed = false;
		fprintf(stderr,
				"[pglite-native] ERROR: proc_exit(%d) escaped single-user session\n",
				(int) proc_exit_code);
        return -1;
    }

    if (single_session_initialized && single_session_identity_locked)
	{
		if (strcmp(locked_dbname, requested_dbname) != 0 ||
			strcmp(locked_username, requested_username) != 0)
		{
			pgl_single_session_cleanup(prev_feed, feed, should_close,
									   jump_installed);
			jump_installed = false;
			fprintf(stderr,
					"[pglite-native] ERROR: session already bound to db=\"%s\" user=\"%s\"; "
					"requested db=\"%s\" user=\"%s\"\n",
                    locked_dbname, locked_username,
                    requested_dbname, requested_username);
            return -1;
        }
    }
    /*
     * Heavy-weight backend initialization. Run this only once per process;
     * subsequent calls will just reuse the existing backend and process
     * additional SQL from the provided stream.
     */
		if (!single_session_initialized)
		{
			/*
			 * initdb/bootstrap can leave us with an already-live standalone backend.
			 * Reuse it directly instead of attempting a second full initialization.
			 */
			if (MyProc != NULL)
			{
			if (MessageContext == NULL)
				MessageContext = AllocSetContextCreate(TopMemoryContext,
													   "MessageContext",
													   ALLOCSET_DEFAULT_SIZES);

			if (row_description_context == NULL)
			{
				row_description_context =
					AllocSetContextCreate(TopMemoryContext,
										  "RowDescriptionContext",
										  ALLOCSET_DEFAULT_SIZES);
				MemoryContextSwitchTo(row_description_context);
				initStringInfo(&row_description_buf);
				MemoryContextSwitchTo(TopMemoryContext);
			}

			/*
			 * initdb/bootstrap leaves the process in a quasi-standalone state.
			 * Mirror pgl_backend() post-init flags before serving SQL.
			 */
			IsPostmasterEnvironment = true;
			IgnoreSystemIndexes = true;
			if (IsBootstrapProcessingMode() || IsInitProcessingMode())
				SetProcessingMode(NormalProcessing);
			if (!from_default_pipe)
				SetConfigOption("search_path", "public,pg_catalog",
								PGC_SUSET, PGC_S_CLIENT);
			/*
			 * Rebuild catalog/relcache view after bootstrap replay state.
			 */
			InvalidateSystemCaches();
			if (TransamVariables != NULL &&
				TransamVariables->nextOid < ((Oid) FirstNormalObjectId))
			{
				/* next OID range will be fixed lazily in GetNewObjectId() */
			}

			/* Ensure query loop starts from a clean command/transaction state. */
			xact_started = false;
			ignore_till_sync = false;
			send_ready_for_query = true;

			strlcpy(locked_dbname, requested_dbname, sizeof(locked_dbname));
			strlcpy(locked_username, requested_username, sizeof(locked_username));
			single_session_identity_locked = true;
			single_session_initialized = true;
		}
		else
		{
			const char *dbname = NULL;

#if PGDEBUG
        printf("# 123: RePostgresSingleUserMain progname=%s for %s feed=%s\n",
               progname, single_argv[0],
               feed == stream ? "<custom>" : IDB_PIPE_SINGLE);
#endif

        main_post();

		/*
		 * Ensure frontend/backend process scaffolding is initialized even when
		 * pgl_initdb() fast-paths on an existing data directory.
		 */
		InitStandaloneProcess(single_argv[0]);
		InitializeGUCOptions();

		/* Parse command-line options. */
		process_postgres_switches(single_argc, single_argv, PGC_POSTMASTER,
								  &dbname);
#if PGDEBUG
		printf("# 134: dbname=%s\n", dbname);
#endif
		if (!SelectConfigFiles(userDoption, progname))
			ereport(ERROR,
					(errmsg("could not load PostgreSQL configuration")));
		checkDataDir();
		ChangeToDataDir();
		LocalProcessControlFile(false);

		process_shared_preload_libraries();
		InitializeMaxBackends();

		/* ? IgnoreSystemIndexes = true; */
		IgnoreSystemIndexes = false;
		process_shmem_requests();

		InitializeShmemGUCs();

		InitializeWalConsistencyChecking();
		CreateSharedMemoryAndSemaphores();
		if (MyProc == NULL)
			InitProcess();

		PgStartTime = GetCurrentTimestamp();

		SetProcessingMode(InitProcessing);
		PDEBUG("# 153: Re-InitPostgres");
		if (am_walsender)
			PDEBUG("# 155: am_walsender == true");
		BaseInit();

		InitPostgres(dbname, InvalidOid,	/* database to connect to */
					 username, InvalidOid,	/* role to connect as */
					 (!am_walsender) ? INIT_PG_LOAD_SESSION_LIBS : 0,
					 NULL);					/* no out_dbname */

        strlcpy(locked_dbname,
                requested_dbname,
                sizeof(locked_dbname));
        strlcpy(locked_username, requested_username, sizeof(locked_username));
        single_session_identity_locked = true;

		PDEBUG("# 164:" __FILE__);

		SetProcessingMode(NormalProcessing);

		BeginReportingGUCOptions();

		if (IsUnderPostmaster && Log_disconnections)
			on_proc_exit(log_disconnections, 0);

		pgstat_report_connect(MyDatabaseId);

		/* Perform initialization specific to a WAL sender process. */
		if (am_walsender)
			InitWalSender();

			if (whereToSendOutput != DestRemote)
				whereToSendOutput = DestDebug;

			if (whereToSendOutput == DestDebug &&
				pglite_debug_enabled_runtime())
				printf("\nPostgreSQL stand-alone backend %s\n", PG_VERSION);

		/*
		 * Create the memory context we will use in the main loop.
		 *
		 * MessageContext is reset once per iteration of the main loop, ie,
		 * upon completion of processing of each command message from the
		 * client.
		 */
		MessageContext = AllocSetContextCreate(TopMemoryContext,
											   "MessageContext",
											   ALLOCSET_DEFAULT_SIZES);

		/*
		 * Create memory context and buffer used for RowDescription messages.
		 * As SendRowDescriptionMessage(), via exec_describe_statement_message(),
		 * is frequently executed for every single statement, we don't want to
		 * allocate a separate buffer every time.
		 */
		row_description_context =
			AllocSetContextCreate(TopMemoryContext,
								  "RowDescriptionContext",
								  ALLOCSET_DEFAULT_SIZES);
		MemoryContextSwitchTo(row_description_context);
		initStringInfo(&row_description_buf);
		MemoryContextSwitchTo(TopMemoryContext);

#define INITDB_SINGLE
#ifdef PGLITE_NATIVE_BUILD
        /*
         * When the native C API installs a protocol hook, it wraps query
         * execution in a PG_TRY/PG_CATCH. In that mode we must *not* swallow
         * ERRORs here, otherwise the C API cannot detect failures.
         */
        if (!pglite_proto_hook_active())
        {
#include "pgl_sjlj.c"
        }
#else
#include "pgl_sjlj.c"
#endif
#undef INITDB_SINGLE

			single_session_initialized = true;
		}
	}

	if (!ignore_till_sync)
		send_ready_for_query = true;	/* initially, or after error */

	prev_allow_system_table_mods = allowSystemTableMods;
	if (from_default_pipe)
		allowSystemTableMods = true;

	/*
	 * Embedded steady-state query path expects regular SQL ERROR to be
	 * recoverable. initdb/bootstrap may run with ExitOnAnyError=true, but
	 * runtime operations must not inherit that sticky mode.
	 */
	ExitOnAnyError = false;

	PG_TRY();
	{
		single_mode_feed = feed;
		pgl_process_sql_stream(feed);
		allowSystemTableMods = prev_allow_system_table_mods;
		pgl_single_session_cleanup(prev_feed, feed, should_close,
								   jump_installed);
		jump_installed = false;
	}
	PG_CATCH();
	{
		allowSystemTableMods = prev_allow_system_table_mods;
		pgl_single_session_cleanup(prev_feed, feed, should_close,
								   jump_installed);
		jump_installed = false;
		PG_RE_THROW();
	}
	PG_END_TRY();

	PDEBUG("# 248: no line-repl requested, exiting and keeping runtime alive");
	return 0;
}

int
pgl_run_single_user_session(int single_argc, char *single_argv[],
                            const char *username, FILE *stream,
                            bool close_stream)
{
    return pgl_run_single_user_session_internal(single_argc, single_argv,
                                                username, stream, close_stream);
}




void
AsyncPostgresSingleUserMain(int argc, char *argv[], const char *username, int async_restart)
{
	const char *dbname = NULL;
PDEBUG("# 254:"__FILE__);

// if (!async_restart)	/* Initialize startup process environment. */
	InitStandaloneProcess(argv[0]);
PDEBUG("# 254:"__FILE__);
// if (!async_restart) /* Set default values for command-line options.	 */
	InitializeGUCOptions();
PDEBUG("# 257:"__FILE__);
// if (!async_restart)	/* Parse command-line options. */
	process_postgres_switches(argc, argv, PGC_POSTMASTER, &dbname);


PDEBUG("# 260:"__FILE__);
	/* Must have gotten a database name, or have a default (the username) */
	if (dbname == NULL)
	{
		dbname = username;
		if (dbname == NULL)
			ereport(FATAL,
					(errcode(ERRCODE_INVALID_PARAMETER_VALUE),
					 errmsg("%s: no database nor user name specified",
							progname)));
	}

PDEBUG("# 291:SelectConfigFiles "__FILE__);
if (async_restart) goto async_db_change;
	/* Acquire configuration parameters */
	if (!SelectConfigFiles(userDoption, progname)) {
        proc_exit(1);
    }
PDEBUG("# 278:SelectConfigFiles "__FILE__);

	checkDataDir();
	ChangeToDataDir();

	/*
	 * Create lockfile for data directory.
	 */
	CreateDataDirLockFile(false);

	/* read control file (error checking and contains config ) */
	LocalProcessControlFile(false);

	/*
	 * process any libraries that should be preloaded at postmaster start
	 */
	process_shared_preload_libraries();

	/* Initialize MaxBackends */
	InitializeMaxBackends();
PDEBUG("# 127"); /* on_shmem_exit stubs call start here */
	/*
	 * Give preloaded libraries a chance to request additional shared memory.
	 */
	process_shmem_requests();

	/*
	 * Now that loadable modules have had their chance to request additional
	 * shared memory, determine the value of any runtime-computed GUCs that
	 * depend on the amount of shared memory required.
	 */
	InitializeShmemGUCs();

	/*
	 * Now that modules have been loaded, we can process any custom resource
	 * managers specified in the wal_consistency_checking GUC.
	 */
	InitializeWalConsistencyChecking();

	CreateSharedMemoryAndSemaphores();

	/*
	 * Remember stand-alone backend startup time,roughly at the same point
	 * during startup that postmaster does so.
	 */
	PgStartTime = GetCurrentTimestamp();

	/*
	 * Create a per-backend PGPROC struct in shared memory. We must do this
	 * before we can use LWLocks.
	 */
	InitProcess();

// main
	SetProcessingMode(InitProcessing);

	/* Early initialization */
	BaseInit();
async_db_change:;

PDEBUG("# 167");
	/*
	 * General initialization.
	 *
	 * NOTE: if you are tempted to add code in this vicinity, consider putting
	 * it inside InitPostgres() instead.  In particular, anything that
	 * involves database access should be there, not here.
	 */
	InitPostgres(dbname, InvalidOid,	/* database to connect to */
				 username, InvalidOid,	/* role to connect as */
                 (!am_walsender) ? INIT_PG_LOAD_SESSION_LIBS : 0,
				 NULL);			/* no out_dbname */

	/*
	 * If the PostmasterContext is still around, recycle the space; we don't
	 * need it anymore after InitPostgres completes.  Note this does not trash
	 * *MyProcPort, because ConnCreate() allocated that space with malloc()
	 * ... else we'd need to copy the Port data first.  Also, subsidiary data
	 * such as the username isn't lost either; see ProcessStartupPacket().
	 */
	if (PostmasterContext)
	{
		MemoryContextDelete(PostmasterContext);
		PostmasterContext = NULL;
	}

	SetProcessingMode(NormalProcessing);

	/*
	 * Now all GUC states are fully set up.  Report them to client if
	 * appropriate.
	 */
	BeginReportingGUCOptions();

	/*
	 * Also set up handler to log session end; we have to wait till now to be
	 * sure Log_disconnections has its final value.
	 */
	if (IsUnderPostmaster && Log_disconnections)
		on_proc_exit(log_disconnections, 0);

	pgstat_report_connect(MyDatabaseId);

	/* Perform initialization specific to a WAL sender process. */
	if (am_walsender)
		InitWalSender();

	/*
	 * Send this backend's cancellation info to the frontend.
	 */
	if (whereToSendOutput == DestRemote)
	{
		StringInfoData buf;

		pq_beginmessage(&buf, 'K');
		pq_sendint32(&buf, (int32) MyProcPid);
		pq_sendint32(&buf, (int32) MyCancelKey);
		pq_endmessage(&buf);
		/* Need not flush since ReadyForQuery will do it. */
	}

	/* Welcome banner for standalone case */
	if (whereToSendOutput == DestDebug &&
		pglite_debug_enabled_runtime())
		printf("\nPostgreSQL stand-alone backend %s\n", PG_VERSION);

	/*
	 * Create the memory context we will use in the main loop.
	 *
	 * MessageContext is reset once per iteration of the main loop, ie, upon
	 * completion of processing of each command message from the client.
	 */
	MessageContext = AllocSetContextCreate(TopMemoryContext, "MessageContext", ALLOCSET_DEFAULT_SIZES);

	/*
	 * Create memory context and buffer used for RowDescription messages. As
	 * SendRowDescriptionMessage(), via exec_describe_statement_message(), is
	 * frequently executed for ever single statement, we don't want to
	 * allocate a separate buffer every time.
	 */
	row_description_context = AllocSetContextCreate(TopMemoryContext, "RowDescriptionContext", ALLOCSET_DEFAULT_SIZES);
	MemoryContextSwitchTo(row_description_context);
	initStringInfo(&row_description_buf);
	MemoryContextSwitchTo(TopMemoryContext);
} // AsyncPostgresSingleUserMain
