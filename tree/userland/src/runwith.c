/*
 * runwith: set a few environment variables and exec a program.
 *
 * The daemon's EXEC passes a NULL environment, so there has been no way to give a
 * program a HOME, which is what an application needs before UIKit will create its
 * state-restoration marker -- and what Flutter needs before it can write its
 * engine's cache.  This is the smallest thing that fills that gap:
 *
 *   runwith HOME=/path TEXT=value ... -- /path/to/program arg ...
 *
 * Everything before "--" is a NAME=VALUE to put in the environment; what follows
 * is the program and its arguments.
 */
#include "mini.h"

extern char **environ;

int
main(int argc, char **argv, char **envp)
{
	static char *env[64];
	char text[2048];
	int used = 0;
	int i;
	int dash = -1;

	/* copy the environment we were given, then add ours */
	for (i = 0; envp[i] != NULL && used < 60; i++) {
		env[used++] = envp[i];
	}
	(void) text;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--") == 0) {
			dash = i;
			break;
		}
		if (used < 60) {
			env[used++] = argv[i];
		}
	}
	env[used] = NULL;

	if (dash < 0 || dash + 1 >= argc) {
		printf("usage: runwith NAME=VALUE ... -- program args\n");
		/* print what we were given, which says how the daemon split it */
		for (i = 0; i < argc; i++) {
			printf("  argv[%d] = %s\n", i, argv[i]);
		}
		return 2;
	}

	execve(argv[dash + 1], &argv[dash + 1], env);
	printf("runwith: execve %s: %s\n", argv[dash + 1], strerror(errno));
	return 127;
}
