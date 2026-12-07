/*
 * devctl: generic libmini helper to write a command to any /dev/hakios-* control node
 * and print its reply (since the ramdisk has no /bin/sh for shell redirection).
 *
 * Usage:
 *   devctl /dev/hakios-speaker init
 *   devctl /dev/hakios-speaker tone 1500 3
 *   devctl /dev/hakios-speaker left
 *   devctl /dev/hakios-backlight raw 800
 */
#include "mini.h"

int
main(int argc, char **argv, char **envp)
{
	int fd;
	char cmd[128];
	int n;
	int rc;
	char answer[4096];
	ssize_t got;

	(void)envp;
	if (argc < 3) {
		printf("usage: devctl <device-path> <cmd> [args...]\n");
		return 1;
	}
	{
		char *at = cmd;
		int i;

		for (i = 2; i < argc && i < 8; i++) {
			const char *piece = argv[i];
			size_t len = strlen(piece);

			if ((size_t)(at - cmd) + len + 2u > sizeof(cmd)) {
				break;
			}
			if (i > 2) {
				*at++ = ' ';
			}
			memcpy(at, piece, len);
			at += len;
		}
		*at++ = '\n';
		*at = 0;
		n = (int)(at - cmd);
	}

	fd = open(argv[1], O_RDWR, 0);
	if (fd < 0) {
		printf("devctl: cannot open %s: %s\n", argv[1], strerror(errno));
		return 1;
	}
	rc = (int)write(fd, cmd, (size_t)n);
	printf("devctl: %s <- \"%s\" (%d), returned %d\n", argv[1], cmd, n, rc);

	got = read(fd, answer, sizeof(answer) - 1);
	if (got > 0) {
		answer[got] = 0;
		printf("%s", answer);
	}
	close(fd);
	return (rc < 0) ? 1 : 0;
}
