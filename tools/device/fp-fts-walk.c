/* Compare physical FTS walks with and without a device boundary. */
#include <errno.h>
#include <fts.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int print_entry(const FTSENT *entry)
{
    const char *path = entry->fts_path;
    const int level = entry->fts_level;

    switch (entry->fts_info) {
    case FTS_D:
        printf("D level=%d st_dev=0x%08jx st_ino=%ju path=%s\n",
               level, (uintmax_t)entry->fts_dev, (uintmax_t)entry->fts_ino, path);
        break;
    case FTS_DP:
        printf("DP level=%d path=%s\n", level, path);
        break;
    case FTS_F:
        printf("F level=%d path=%s\n", level, path);
        break;
    case FTS_SL:
    case FTS_SLNONE:
        printf("SL level=%d path=%s\n", level, path);
        break;
    case FTS_DC:
        printf("DC level=%d path=%s\n", level, path);
        return 1;
    case FTS_DNR:
    case FTS_ERR:
    case FTS_NS:
        printf("ERROR level=%d info=%u errno=%d (%s) path=%s\n",
               level, (unsigned int)entry->fts_info, entry->fts_errno,
               strerror(entry->fts_errno), path);
        return 1;
    default:
        printf("ENTRY level=%d info=%u path=%s\n", level,
               (unsigned int)entry->fts_info, path);
        break;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const int xdev = argc > 1 && strcmp(argv[1], "--xdev") == 0;
    if (argc != 2 + xdev) {
        fprintf(stderr, "usage: %s [--xdev] directory\n", argv[0]);
        return 2;
    }

    char *paths[] = {argv[1 + xdev], NULL};
    int options = FTS_PHYSICAL | FTS_NOCHDIR;
    if (xdev) {
        options |= FTS_XDEV;
    }

    printf("xdev=%d euid=%ju root=%s\n", xdev, (uintmax_t)geteuid(), paths[0]);
    FTS *walk = fts_open(paths, options, NULL);
    if (walk == NULL) {
        perror("fts_open");
        return 1;
    }

    int failed = 0;
    for (;;) {
        errno = 0;
        FTSENT *entry = fts_read(walk);
        if (entry == NULL) {
            if (errno != 0) {
                perror("fts_read");
                failed = 1;
            }
            break;
        }
        failed |= print_entry(entry);
    }

    if (fts_close(walk) != 0) {
        perror("fts_close");
        failed = 1;
    }
    return failed;
}
