/*
 * vcpctl: send one command word to /dev/hakios-vcp and print the exact status reply.
 * Usage: vcpctl status|ro|hyp|p1a1|p1a2|stop
 */
#include "mini.h"

int
main(int argc, char **argv, char **envp)
{
	int fd;
	ssize_t written, got;
	char answer[1024];

	(void)envp;
	if (argc < 2) {
		printf("usage: vcpctl status|ro|hyp|p1a1|p1a2|stop\n");
		return 2;
	}
	fd = open("/dev/hakios-vcp", O_RDWR, 0);
	if (fd < 0) {
		printf("vcpctl: open /dev/hakios-vcp: errno %d (%s)\n", errno, strerror(errno));
		return 1;
	}
	written = write(fd, argv[1], strlen(argv[1]));
	if (written < 0) {
		printf("vcpctl: write %s: errno %d (%s)\n", argv[1], errno, strerror(errno));
		close(fd);
		return 1;
	}
	close(fd);

	fd = open("/dev/hakios-vcp", O_RDONLY, 0);
	if (fd >= 0) {
		got = read(fd, answer, sizeof(answer) - 1);
		close(fd);
		if (got > 0) {
			answer[got] = 0;
			printf("vcpctl: %s -> %s", argv[1], answer);
			if (answer[got - 1] != '\n') printf("\n");
		}
	}
	return 0;
}
