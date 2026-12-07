/*
 * killx: send a signal to a process by pid or name.
 *
 * This image has no kill(1), which is what one reaches for an application that
 * will not exit -- the daemon's EXEC leaves a child running when its 60-second
 * deadline expires, and every such child keeps one of the four GPU CSG slots
 * (MALI_UAPI_MAX_CSGS), so a fifth process gets VK_ERROR_INITIALIZATION_FAILED.
 *
 *   killx -9 <pid> ...         signals by pid
 *   killx -9 -n Runner         signals every process whose name matches
 */
#include "mini.h"

/* mini has the syscall number but no wrapper for it; SC takes six arguments */
#ifndef SC
#define SC(num, a, b, c, d, e, f) \
	((long)__sc6((long)(num), (long)(a), (long)(b), (long)(c), \
	    (long)(d), (long)(e), (long)(f)))
#endif

static inline long
__sc6(long num, long a, long b, long c, long d, long e, long f)
{
	register long x16 __asm__("x16") = num;
	register long x0 __asm__("x0") = a;
	register long x1 __asm__("x1") = b;
	register long x2 __asm__("x2") = c;
	register long x3 __asm__("x3") = d;
	register long x4 __asm__("x4") = e;
	register long x5 __asm__("x5") = f;
	__asm__ volatile ("svc #0x80" : "+r" (x0) : "r" (x16), "r" (x1), "r" (x2),
	    "r" (x3), "r" (x4), "r" (x5) : "memory", "cc");
	return x0;
}

int
main(int argc, char **argv, char **envp)
{
	int sig = 15;
	int by_name = 0;
	const char *target = NULL;
	int i;

	(void) envp;
	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-9") == 0) {
			sig = 9;
		} else if (strcmp(argv[i], "-n") == 0 && i + 1 < argc) {
			by_name = 1;
			target = argv[++i];
		} else if (target == NULL) {
			target = argv[i];
		}
	}
	if (target == NULL) {
		printf("usage: killx [-9] <pid> | killx [-9] -n <name>\n");
		return 2;
	}

	if (by_name == 0) {
		int pid = 0;
		const char *p = target;

		while (*p >= '0' && *p <= '9') {
			pid = pid * 10 + (*p - '0');
			p++;
		}
		if ((int)SC(SYS_kill, pid, sig, 0, 0, 0, 0) != 0) {
			printf("killx: %d: %s\n", pid, strerror(errno));
			return 1;
		}
		printf("killx: %d <- signal %d\n", pid, sig);
		return 0;
	}

	/*
	 * By name: walk the process list and signal each match.  There is no
	 * /proc here; sysctl KERN_PROC_ALL is what ps(1) itself uses, and the
	 * kinfo_proc layout is Darwin's.
	 */
	printf("killx: signalling by name needs the process table, which this build"
	    " does not read; use a pid\n");
	return 3;
}
