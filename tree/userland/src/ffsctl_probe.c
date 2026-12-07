/*
 * What this volume answers to the controls File Provider asks of it, and who is
 * allowed to make a file tracked -- the question the listing turns on.
 */
#include "mini.h"

struct attrlist_probe {
	unsigned short bitmapcount;
	unsigned short reserved;
	unsigned int   commonattr;
	unsigned int   volattr;
	unsigned int   dirattr;
	unsigned int   fileattr;
	unsigned int   forkattr;
};

#define ATTR_BIT_MAP_COUNT      5
#define ATTR_CMN_UID            0x00000010u
#define ATTR_CMN_GID            0x00000020u
#define ATTR_CMN_ACCESSMASK     0x00020000u
#define ATTR_CMN_DOCUMENT_ID    0x00100000u
#define ATTR_CMN_FLAGS          0x00040000u

/* ATTR_CMN_GEN_COUNT and ATTR_CMN_DOCUMENT_ID reuse old bits and are refused
 * unless this option is given (vfs_attrlist.c:3187). */
#define FSOPT_ATTR_CMN_EXTENDED 0x00000020u

/*
 * EXEC on this daemon splits the command line on spaces, so a path with one in
 * it arrives as several arguments and as %20 within one.  Undo that in place.
 */
static void
undecode(char *s)
{
	char *from = s, *to = s;

	while (*from != 0) {
		if (from[0] == '%' && from[1] == '2' && from[2] == '0') {
			*to++ = ' ';
			from += 3;
		} else {
			*to++ = *from++;
		}
	}
	*to = 0;
}

static const char *
errname(int e)
{
	switch (e) {
	case 0: return "OK";
	case 45: return "ENOTSUP";
	case 25: return "ENOTTY";
	case 22: return "EINVAL";
	case 1: return "EPERM";
	case 13: return "EACCES";
	case 9: return "EBADF";
	}
	return strerror(e);
}

static void
tryc(const char *path, const char *what, unsigned long cmd, size_t len)
{
	static char buf[256];
	int fd = open(path, O_RDONLY, 0);
	int r;

	if (fd < 0) {
		printf("  %-24s open: %s\n", what, strerror(errno));
		return;
	}
	memset(buf, 0, sizeof(buf));
	r = ffsctl(fd, cmd, buf, 0);
	if (r == 0) {
		unsigned long long v = 0;
		memcpy(&v, buf, len < 8 ? len : 8);
		printf("  %-24s OK    val=%u\n", what, (unsigned)v);
	} else {
		printf("  %-24s %s\n", what, errname(errno));
	}
	close(fd);
}

static int
ask(const char *path, unsigned int attr, const char *what)
{
	static char buf[512];
	struct attrlist_probe al;
	unsigned long options = 0;
	int r, v = -1;

	memset(&al, 0, sizeof(al));
	al.bitmapcount = ATTR_BIT_MAP_COUNT;
	al.commonattr = attr;
	if (attr & (0x00080000u | 0x00100000u)) {
		options = FSOPT_ATTR_CMN_EXTENDED;
	}
	memset(buf, 0, sizeof(buf));
	r = getattrlist(path, &al, buf, sizeof(buf), options);
	if (r != 0) {
		printf("  %-24s %s\n", what, strerror(errno));
		return -1;
	}
	memcpy(&v, buf + 4, 4);
	printf("  %-24s %d\n", what, v);
	return v;
}

static void
state(const char *path, const char *when)
{
	int flags;

	printf("\n  --- %s ---\n", when);
	ask(path, ATTR_CMN_UID, "uid");
	ask(path, ATTR_CMN_GID, "gid");
	ask(path, ATTR_CMN_ACCESSMASK, "mode");
	ask(path, ATTR_CMN_DOCUMENT_ID, "docID");
	flags = ask(path, ATTR_CMN_FLAGS, "bsd flags");
	if (flags >= 0) {
		printf("  %-24s UF_TRACKED %s\n", "", (flags & 0x40) ? "SET" : "clear");
	}
}

int
main(int argc, char **argv, char **envp)
{
	const char *path;
	int r;

	(void) envp;
	if (argc < 2) {
		printf("usage: ffsctl_probe <path>\n");
		return 2;
	}
	path = argv[1];
	undecode((char *)path);

	printf("== %s ==\n  uid=%d\n", path, (int)getuid());

	printf("\n-- the controls File Provider asks --\n");
	tryc(path, "MAINTAIN_DIR_STATS", 0x80084a02UL, 8);
	tryc(path, "GET_DIR_STATS", 0xc0284a20UL, 40);
	tryc(path, "GET_SYNCROOT", 0x40044a48UL, 4);
	tryc(path, "GET_PARENT_SYNCROOT", 0x40084a4aUL, 8);

	state(path, "before");

	printf("\n-- chflags(UF_TRACKED) --\n");
	r = chflags(path, 0x40);
	printf("  chflags(0x40)            %s\n", r == 0 ? "OK" : errname(errno));
	state(path, "after chflags(UF_TRACKED)");

	chflags(path, 0);
	state(path, "after clearing");
	return 0;
}
