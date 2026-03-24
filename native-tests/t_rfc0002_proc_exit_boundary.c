#include "test_util.h"

#include <stdbool.h>
#include <setjmp.h>

extern void pg_proc_exit(int code);
extern void pglite_set_proc_exit_jump(sigjmp_buf *target,
									  volatile int *exit_code_target);
extern void pglite_reset_last_proc_exit(void);
extern bool pglite_consume_last_proc_exit(int *exit_code);

int
main(void)
{
	volatile int boundary_exit_code = -1;
	int consumed_exit_code = -1;
	sigjmp_buf boundary;

	/*
	 * RFC 0002 AC #5 (boundary core):
	 * explicit proc_exit(code) should transfer to installed operation boundary
	 * instead of terminating host process, and code must be observable.
	 */
	pglite_reset_last_proc_exit();
	pglite_set_proc_exit_jump(&boundary, &boundary_exit_code);

	if (sigsetjmp(boundary, 1) == 0)
	{
		pg_proc_exit(77);
		tu_die("pg_proc_exit unexpectedly returned");
	}

	tu_assert(boundary_exit_code == 77, "boundary observed proc_exit code");
	tu_assert(pglite_consume_last_proc_exit(&consumed_exit_code),
			  "proc_exit record is available");
	tu_assert(consumed_exit_code == 77, "consumed proc_exit code matches");
	tu_assert(!pglite_consume_last_proc_exit(NULL),
			  "proc_exit record is one-shot");

	return 0;
}
