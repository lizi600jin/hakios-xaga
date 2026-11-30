/*
 * mkskel — create the directories an iPhone's storage has, with the owner and
 * mode each one carries on a real device.
 *
 * The image this system boots has no /private/var skeleton: Media and Library
 * exist because processes made them, and Library/FileProvider Storage -- the
 * one the Files app lists as "On My iPhone" -- never got made at all. Nothing
 * here deletes or replaces anything: a path that already exists has its mode
 * and owner restated, and a path occupied by a file is reported and left.
 *
 *   mkskel            make what is missing, leave the rest alone
 *   mkskel --check    report what is there, change nothing
 *
 * Directories that already exist are reported and not restated. The image
 * boots with /private/var/mobile at 0711 and Media at 0750, which is how the
 * system's own code made them; the skeleton's 0755 is what a fresh image
 * needs, not a correction to apply to a live one. Only the three paths that
 * are actually absent get made.
 */
#import <Foundation/Foundation.h>
#include <sys/stat.h>
#include <dirent.h>
#include <errno.h>

#define MOBILE_UID 501
#define MOBILE_GID 501

struct entry {
	const char *path;
	mode_t      mode;
};

/* 501:501 is mobile:mobile. Media and everything under DCIM is 0755 so the
 * file provider and the photo library can walk it; FileProvider Storage is
 * 0700 because on a phone only mobile may list what is inside. */
static const struct entry kSkeleton[] = {
	{ "/private/var/mobile",                                    0755 },
	{ "/private/var/mobile/Media",                              0755 },
	{ "/private/var/mobile/Media/DCIM",                         0755 },
	{ "/private/var/mobile/Media/DCIM/100APPLE",                0755 },
	{ "/private/var/mobile/Media/Recordings",                   0755 },
	{ "/private/var/mobile/Library",                            0755 },
	{ "/private/var/mobile/Library/FileProvider Storage",        0700 },
	{ "/private/var/mobile/Library/FileProvider Storage/Downloads", 0700 },
};

static int
one(const struct entry *e, int check)
{
	struct stat st;

	if (stat(e->path, &st) == 0) {
		if (!S_ISDIR(st.st_mode)) {
			printf("  %-56s is a file, left alone\n", e->path);
			return 0;
		}
		printf("  %-56s there, %04o %d:%d (left as it is)\n", e->path,
		    (unsigned)(st.st_mode & 07777), (int)st.st_uid, (int)st.st_gid);
		return 0;
	}
	if (check) {
		printf("  %-56s MISSING\n", e->path);
		return 1;
	}
	if (mkdir(e->path, e->mode) != 0 && errno != EEXIST) {
		printf("  %-56s mkdir failed: %s\n", e->path, strerror(errno));
		return 1;
	}
	if (chmod(e->path, e->mode) != 0 || chown(e->path, MOBILE_UID, MOBILE_GID) != 0) {
		printf("  %-56s made, but mode/owner failed: %s\n", e->path, strerror(errno));
		return 1;
	}
	printf("  %-56s made %04o %d:%d\n", e->path, (unsigned)e->mode, MOBILE_UID, MOBILE_GID);
	return 0;
}

int
main(int argc, char **argv)
{
	int check = argc >= 2 && strcmp(argv[1], "--check") == 0;
	int bad = 0;
	size_t n = sizeof(kSkeleton) / sizeof(kSkeleton[0]);

	printf("mkskel: %s %zu directories\n", check ? "checking" : "making", n);
	for (size_t i = 0; i < n; i++) {
		bad += one(&kSkeleton[i], check);
	}

	/* Downloads is the one the Files app shows first; say whether it is
	 * reachable, because a missing one looks like an empty listing. */
	struct stat st;
	if (stat("/private/var/mobile/Media/Downloads", &st) != 0) {
		printf("  note: Media/Downloads is not there (the Files app makes it on demand)\n");
	}
	printf("mkskel: %s\n", bad == 0 ? "done" : "finished with problems");
	return bad == 0 ? 0 : 1;
}
