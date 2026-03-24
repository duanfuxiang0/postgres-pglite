#include <stdio.h>
#include <unistd.h>

#include "pglite/result_hook.h"

static void
require_int(int got, int expected, const char *label)
{
	if (got != expected)
	{
		fprintf(stderr, "FAIL: %s: got %d expected %d\n", label, got, expected);
		_exit(1);
	}
}

int
main(void)
{
	PgliteProtoHook hook1 = {0};
	PgliteProtoHook hook2 = {0};

	require_int(pglite_proto_install_hook(&hook1), 1, "install hook1");
	require_int(pglite_proto_install_hook(&hook2), 0, "reject install hook2");
	pglite_proto_clear_hook(&hook1);
	require_int(pglite_proto_install_hook(&hook2), 1, "install hook2 after clear");
	pglite_proto_clear_hook(&hook2);

	return 0;
}
