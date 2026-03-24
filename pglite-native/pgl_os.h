#pragma once


#include <sys/stat.h>


#include <stdio.h> // FILE
#include <limits.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

char IDB_PIPE_BOOT[PATH_MAX] = {0};
char IDB_PIPE_SINGLE[PATH_MAX] = {0};

FILE* IDB_PIPE_FP = NULL;
int IDB_STAGE = 0;


/*
 * and now popen will return predefined slot from a file list
 * as file handle in initdb.c
 */

FILE *pgl_popen(const char *command, const char *type) {
	(void) type;
    if (IDB_STAGE>1) {
    	fprintf(stderr,"# popen[%s]\n", command);
    	return stderr;
    }

    if (!IDB_STAGE) {
		if (IDB_PIPE_BOOT[0] == '\0') {
			fprintf(stderr, "# popen[%s] (BOOT) failed: pipe path unset\n", command);
			return NULL;
		}
        fprintf(stderr,"# popen[%s] (BOOT)\n", command);
        IDB_PIPE_FP = fopen( IDB_PIPE_BOOT, "w");
        IDB_STAGE = 1;
    } else {
		if (IDB_PIPE_SINGLE[0] == '\0') {
			fprintf(stderr, "# popen[%s] (SINGLE) failed: pipe path unset\n", command);
			return NULL;
		}
        fprintf(stderr,"# popen[%s] (SINGLE)\n", command);
        IDB_PIPE_FP = fopen( IDB_PIPE_SINGLE, "w");
        IDB_STAGE = 2;
    }

    return IDB_PIPE_FP;
}

#define popen(command, mode) pgl_popen(command, mode)

int
pgl_pclose(FILE *stream) {
    if (IDB_STAGE==1)
        fprintf(stderr,"# pg_pclose(%s) 133:" __FILE__ "\n" , IDB_PIPE_BOOT);
    if (IDB_STAGE==2)
        fprintf(stderr,"# pg_pclose(%s) 135:" __FILE__ "\n" , IDB_PIPE_SINGLE);

    if (IDB_PIPE_FP) {
        fflush(IDB_PIPE_FP);
        fclose(IDB_PIPE_FP);
        IDB_PIPE_FP = NULL;
    }
    return 0;
}


