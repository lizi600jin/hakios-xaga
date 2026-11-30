/*
 * Restart SpringBoard so it reads the preference just written. iOS here has ps
 * but no kill, and launchd restarts SpringBoard on its own when it exits.
 *
 *   sbrestart            SIGTERM the process named SpringBoard
 *   sbrestart <name>     ... any process by name
 *   sbrestart --list     names of the processes it can see
 */
#import <Foundation/Foundation.h>
#include <signal.h>
#include <sys/sysctl.h>

static pid_t
pidOf(const char *want)
{
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0 };
	size_t size = 0;
	struct kinfo_proc *procs;
	pid_t found = 0;

	if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0 || size == 0) {
		return 0;
	}
	procs = malloc(size);
	if (procs == NULL) {
		return 0;
	}
	if (sysctl(mib, 4, procs, &size, NULL, 0) != 0) {
		free(procs);
		return 0;
	}
	for (size_t off = 0; off + sizeof(struct kinfo_proc) <= size; off += sizeof(struct kinfo_proc)) {
		struct kinfo_proc *p = (struct kinfo_proc *) ((char *) procs + off);
		char name[2 * MAXCOMLEN + 1] = { 0 };

		/* p_comm is what ps prints; pbsd.pbi_name is longer when set */
		strlcpy(name, p->kp_proc.p_comm, sizeof(name));
		if (strcmp(name, want) == 0) {
			found = p->kp_proc.p_pid;
			break;
		}
	}
	free(procs);
	return found;
}

int
main(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--list") == 0) {
			int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0 };
			size_t size = 0;
			struct kinfo_proc *procs;

			if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0) return 1;
			procs = malloc(size);
			if (procs == NULL) return 1;
			if (sysctl(mib, 4, procs, &size, NULL, 0) != 0) return 1;
			for (size_t off = 0; off + sizeof(struct kinfo_proc) <= size; off += sizeof(struct kinfo_proc)) {
				struct kinfo_proc *p = (struct kinfo_proc *) ((char *) procs + off);
				printf("%6d %s\n", p->kp_proc.p_pid, p->kp_proc.p_comm);
			}
			free(procs);
			return 0;
		}
	}

	const char *want = argc >= 2 ? argv[1] : "SpringBoard";
	pid_t pid = pidOf(want);

	if (pid == 0) {
		fprintf(stderr, "sbrestart: no process named %s\n", want);
		return 1;
	}
	if (kill(pid, SIGTERM) != 0) {
		fprintf(stderr, "sbrestart: kill(%d) failed: %s\n", pid, strerror(errno));
		return 1;
	}
	printf("sbrestart: SIGTERM to %s (pid %d); launchd restarts it\n", want, pid);
	return 0;
}
