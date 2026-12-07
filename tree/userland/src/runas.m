/*
 * runas — run a program as another user, for tools that refuse to work as root.
 *
 * fileproviderctl says "running as root, file operations might not work
 * correctly" and lists a different set of providers than the one mobile sees,
 * because the provider registrations are per-user. iOS has no su or sudo, and
 * EXEC hands over root, so this is the way to ask as mobile.
 *
 *   runas mobile /usr/bin/fileproviderctl listproviders
 *   runas mobile --env HOME=/private/var/mobile /bin/sh -c '...'
 */
#import <Foundation/Foundation.h>
#include <pwd.h>
#include <unistd.h>
#include <errno.h>

int
main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: runas <user> [--env K=V]... <program> [args...]\n");
		return 2;
	}
	struct passwd *pw = getpwnam(argv[1]);

	if (pw == NULL) {
		fprintf(stderr, "runas: no such user: %s\n", argv[1]);
		return 2;
	}

	int i = 2;

	/* HOME has to point at the target user's home or the tools look in the
	 * wrong Preferences and Containers directories. */
	if (setenv("HOME", pw->pw_dir, 1) != 0) {
		fprintf(stderr, "runas: setenv(HOME) failed: %s\n", strerror(errno));
		return 2;
	}
	while (i < argc - 1 && strncmp(argv[i], "--env", 5) == 0) {
		if (strcmp(argv[i], "--env") == 0 && i + 1 < argc - 1) {
			char *kv = strdup(argv[++i]);
			char *eq = strchr(kv, '=');

			if (eq != NULL) {
				*eq = '\0';
				setenv(kv, eq + 1, 1);
			}
			free(kv);
		} else if (strncmp(argv[i], "--env=", 6) == 0) {
			char *kv = strdup(argv[i] + 6);
			char *eq = strchr(kv, '=');

			if (eq != NULL) {
				*eq = '\0';
				setenv(kv, eq + 1, 1);
			}
			free(kv);
		}
		i++;
	}
	if (i >= argc) {
		fprintf(stderr, "runas: no program given\n");
		return 2;
	}
	if (chdir(pw->pw_dir) != 0) {
		/* not fatal: some calls do not care where they start */
	}
	if (setgid(pw->pw_gid) != 0 || setuid(pw->pw_uid) != 0) {
		fprintf(stderr, "runas: cannot become %s (%u:%u): %s\n", argv[1],
		    pw->pw_uid, pw->pw_gid, strerror(errno));
		return 2;
	}
	execv(argv[i], &argv[i]);
	fprintf(stderr, "runas: exec %s failed: %s\n", argv[i], strerror(errno));
	return 127;
}
