/*
 * gpuebctl: write one command to /dev/hakios-gpueb and say what happened.
 *
 * The device does the work; this is the smallest thing that can open it and write a word,
 * which is all that is needed to drive a handshake one step at a time from the host. It
 * exists because the daemon's EXEC has no shell to redirect with, and PUT writes a temporary
 * file and renames -- neither can write to a device node.
 *
 *   gpuebctl probe | init | on | off
 */

#include "mini.h"

int
main(int argc, char **argv, char **envp)
{
	int fd;
	int error;
	ssize_t written;

	(void)envp;
	if (argc < 2) {
		printf("gpuebctl: usage: gpuebctl probe|init|on|off\n");
		return 2;
	}

	fd = open("/dev/hakios-gpueb", O_WRONLY, 0);
	if (fd < 0) {
		printf("gpuebctl: open /dev/hakios-gpueb: errno %d (%s)\n", errno, strerror(errno));
		return 1;
	}

	written = write(fd, argv[1], strlen(argv[1]));
	error = errno;
	(void)close(fd);

	if (written < 0) {
		printf("gpuebctl: write %s: errno %d (%s)\n", argv[1], error, strerror(error));
		return 1;
	}

	/*
	 * Read the answer back.
	 *
	 * The log line is still written, but a line that long loses its tail when another
	 * processor prints in the middle of it -- which is exactly what happened to the first
	 * INIT reply. This is the copy that cannot be interleaved.
	 */
	{
		char answer[320];
		ssize_t got;

		fd = open("/dev/hakios-gpueb", O_RDONLY, 0);
		if (fd >= 0) {
			got = read(fd, answer, sizeof(answer) - 1);
			(void)close(fd);
			if (got > 0) {
				answer[got] = 0;
				printf("gpuebctl: %s -> %s\n", argv[1], answer);
			} else {
				printf("gpuebctl: %s: no answer to read (errno %d)\n",
				    argv[1], errno);
			}
		}
	}
	return 0;
}
