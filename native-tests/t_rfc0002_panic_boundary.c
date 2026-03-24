#include "test_util.h"

#include <stdbool.h>
#include <setjmp.h>

/*
 * Keep this test boundary-focused and independent from backend internals:
 * assert PANIC transfer semantics via operation boundary + termination record.
 */
extern void pglite_set_proc_exit_jump(sigjmp_buf *target,
									  volatile int *exit_code_target);
extern void pglite_reset_last_termination(void);
extern bool pglite_consume_last_termination(int *kind, int *exit_code);
extern void pglite_jump_for_panic(void);

enum
{
	PGLITE_TERM_NONE = 0,
	PGLITE_TERM_PROC_EXIT = 1,
	PGLITE_TERM_PANIC = 2
};

int
main(void)
{
	volatile int boundary_exit_code = -1;
	int kind = PGLITE_TERM_NONE;
	int exit_code = -1;
	sigjmp_buf boundary;

	/*
	 * RFC 0002 AC #6 (boundary core):
	 * PANIC must transfer to host boundary and record PANIC termination,
	 * without aborting the host process.
	 */
	pglite_reset_last_termination();
	pglite_set_proc_exit_jump(&boundary, &boundary_exit_code);

	if (sigsetjmp(boundary, 1) == 0)
	{
		pglite_jump_for_panic();
		tu_die("pglite_jump_for_panic unexpectedly returned");
	}

	tu_assert(boundary_exit_code == 0, "boundary observed panic transfer");
	tu_assert(pglite_consume_last_termination(&kind, &exit_code),
			  "panic termination record is available");
	tu_assert(kind == PGLITE_TERM_PANIC, "termination kind is PANIC");
	tu_assert(exit_code == 0, "panic termination exit_code is 0");
	tu_assert(!pglite_consume_last_termination(&kind, &exit_code),
			  "panic termination record is one-shot");

	return 0;
}
