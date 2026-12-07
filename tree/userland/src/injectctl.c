/*
 * injectctl: libmini helper for live runtime inspection/injection via sysctl
 * kern.exec_inject (CTLFLAG_RW, bsd/kern/kern_exec.c) and signal delivery.
 *
 * Usage:
 *   injectctl show
 *   injectctl get <sysctl-name>
 *   injectctl add <library> <prog1> [prog2 ...]
 *   injectctl set <value>
 *   injectctl sig <pid> <signum>
 */
#include "mini.h"

static int
parse_int(const char *s, int *out)
{
	int v = 0;
	int neg = 0;

	if (s == NULL || *s == 0) {
		return -1;
	}
	if (*s == '-') {
		neg = 1;
		s++;
	}
	if (*s < '0' || *s > '9') {
		return -1;
	}
	while (*s >= '0' && *s <= '9') {
		v = v * 10 + (*s - '0');
		s++;
	}
	if (*s != 0) {
		return -1;
	}
	*out = neg ? -v : v;
	return 0;
}

static int
cmd_get(const char *name)
{
	char buf[512];
	size_t len = sizeof(buf) - 1;

	memset(buf, 0, sizeof(buf));
	if (sysctlbyname(name, buf, &len, NULL, 0) != 0) {
		printf("injectctl: sysctl get %s failed: %s\n", name, strerror(errno));
		return 1;
	}
	buf[sizeof(buf) - 1] = 0;
	printf("%s = %s\n", name, buf);
	return 0;
}

static int
cmd_set_raw(const char *val)
{
	size_t len = strlen(val);

	if (len >= 512) {
		printf("injectctl: value too long (%lu >= 512)\n", (unsigned long)len);
		return 1;
	}
	if (sysctlbyname("kern.exec_inject", NULL, NULL, val, len + 1) != 0) {
		printf("injectctl: sysctl set kern.exec_inject failed: %s\n", strerror(errno));
		return 1;
	}
	return cmd_get("kern.exec_inject");
}

static int
cmd_add(int argc, char **argv)
{
	char buf[512];
	size_t len = sizeof(buf) - 1;
	size_t cur;
	int i;

	if (argc < 4) {
		printf("usage: injectctl add <library> <prog1> [prog2 ...]\n");
		return 1;
	}
	memset(buf, 0, sizeof(buf));
	if (sysctlbyname("kern.exec_inject", buf, &len, NULL, 0) != 0) {
		printf("injectctl: sysctl get kern.exec_inject failed: %s\n", strerror(errno));
		return 1;
	}
	buf[sizeof(buf) - 1] = 0;
	cur = strlen(buf);
	if (cur > 0) {
		if (cur + 2 >= sizeof(buf)) {
			printf("injectctl: buffer full\n");
			return 1;
		}
		buf[cur++] = ';';
		buf[cur++] = ' ';
	}
	for (i = 2; i < argc; i++) {
		size_t wlen = strlen(argv[i]);

		if (cur + (i > 2 ? 1u : 0u) + wlen + 1u >= sizeof(buf)) {
			printf("injectctl: kern.exec_inject would exceed 511 bytes\n");
			return 1;
		}
		if (i > 2) {
			buf[cur++] = ' ';
		}
		memcpy(buf + cur, argv[i], wlen);
		cur += wlen;
	}
	buf[cur] = 0;
	return cmd_set_raw(buf);
}

static int
cmd_sig(int argc, char **argv)
{
	int pid = 0;
	int sig = 0;
	long rc;

	if (argc < 4 || parse_int(argv[2], &pid) != 0 || parse_int(argv[3], &sig) != 0) {
		printf("usage: injectctl sig <pid> <signum>\n");
		return 1;
	}
	rc = mini_syscall(SYS_kill, pid, sig, 0, 0, 0, 0);
	if (rc < 0) {
		printf("injectctl: kill(%d, %d) failed: %s\n", pid, sig, strerror(errno));
		return 1;
	}
	printf("injectctl: kill(%d, %d) ok\n", pid, sig);
	return 0;
}

int
main(int argc, char **argv, char **envp)
{
	(void)envp;
	if (argc < 2 || strcmp(argv[1], "show") == 0) {
		return cmd_get("kern.exec_inject");
	}
	if (strcmp(argv[1], "get") == 0 && argc >= 3) {
		return cmd_get(argv[2]);
	}
	if (strcmp(argv[1], "add") == 0) {
		return cmd_add(argc, argv);
	}
	if (strcmp(argv[1], "set") == 0 && argc >= 3) {
		return cmd_set_raw(argv[2]);
	}
	if (strcmp(argv[1], "sig") == 0) {
		return cmd_sig(argc, argv);
	}
	printf("usage: injectctl show | get <name> | add <lib> <prog...> | set <val> | sig <pid> <sig>\n");
	return 1;
}
