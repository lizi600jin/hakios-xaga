/*
 * chown a path, for making a file that hakid wrote (as root) belong to the user
 * that File Provider runs as.  Without that, LocalStorageFileProvider's
 * fchflags(fd, UF_TRACKED) comes back EACCES, fpfs_track_document fails, the
 * document id stays 0, and every regular file is dropped from the listing --
 * vnode_authattr wants KAUTH_VNODE_WRITE_SECURITY for a flag change, which on a
 * root-owned file only root has.
 */
#include "mini.h"

static void
undecode(char *s)
{
	char *from = s, *to = s;

	while (*from != 0) {
		if (from[0] == '%' && from[1] == '2' &&
		    (from[2] == '0' || from[2] == 'F' || from[2] == 'f')) {
			*to++ = (from[2] == '0') ? ' ' : '/';
			from += 3;
		} else {
			*to++ = *from++;
		}
	}
	*to = 0;
}

/* atoi, since mini has no stdlib to speak of */
static int
num(const char *s)
{
	int v = 0;

	while (*s >= '0' && *s <= '9') {
		v = v * 10 + (*s - '0');
		s++;
	}
	return v;
}

int
main(int argc, char **argv, char **envp)
{
	char *path;

	(void) envp;
	if (argc < 3) {
		printf("usage: chownx <uid> <gid> <path>\n");
		return 2;
	}
	path = argv[3];
	if (argc > 3) {
		undecode(path);
	}
	if (chown(path, num(argv[1]), num(argv[2])) != 0) {
		printf("  chown %s %s:%s failed: %s\n", path, argv[1], argv[2], strerror(errno));
		return 1;
	}
	printf("  chown %s -> %s:%s ok\n", path, argv[1], argv[2]);
	return 0;
}
