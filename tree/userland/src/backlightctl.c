/*
 * backlightctl: write a command to /dev/hakios-backlight and print what it prints.
 *
 * The image has no shell, so the sequence "dump, change something, dump again" needs a program
 * on this side. The driver does the work; this only carries the words.
 *
 *   backlightctl dump
 *   backlightctl raw
 *   backlightctl set <hexoff> <hexval>
 *   backlightctl level <0..4095>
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
	if (argc < 2) {
		printf("usage: backlightctl dump|raw|set <hexoff> <hexval>|level <n>\n");
		return 1;
	}
	/* libmini has strcpy and strlen, not snprintf: the pieces are joined by hand. */
	{
		char *at = cmd;
		int i;

		for (i = 1; i < argc && i < 4; i++) {
			const char *piece = argv[i];
			size_t len = strlen(piece);

			if ((size_t)(at - cmd) + len + 2u > sizeof(cmd)) {
				break;
			}
			if (i > 1) {
				*at++ = ' ';
			}
			memcpy(at, piece, len);
			at += len;
		}
		*at++ = '\n';
		*at = 0;
		n = (int)(at - cmd);
	}

	fd = open("/dev/hakios-backlight", O_RDWR, 0);
	if (fd < 0) {
		printf("backlightctl: cannot open /dev/hakios-backlight: %s\n", strerror(errno));
		printf("backlightctl: the driver needs bl=1 on the kernel's command line\n");
		return 1;
	}
	rc = (int)write(fd, cmd, (size_t)n);
	printf("backlightctl: wrote \"%s\" (%d), returned %d\n", cmd, n, rc);

	got = read(fd, answer, sizeof(answer) - 1);
	if (got > 0) {
		answer[got] = 0;
		printf("%s", answer);
	}
	close(fd);
	return 0;
}
