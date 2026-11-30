/* Read vnode and mount metadata for each supplied path on Darwin. */
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

static int print_error(const char *operation, int error)
{
    printf("  %s error=%d (%s)\n", operation, error, strerror(error));
    return 1;
}

static void print_stat(const char *operation, const struct stat *st)
{
    printf("  %s st_dev=0x%08" PRIx32 " st_ino=%ju mode=%06o"
           " uid=%ju gid=%ju size=%jd\n",
           operation, (uint32_t)st->st_dev, (uintmax_t)st->st_ino,
           (unsigned int)st->st_mode, (uintmax_t)st->st_uid,
           (uintmax_t)st->st_gid, (intmax_t)st->st_size);
}

static int inspect_path(const char *path)
{
    struct stat st;
    struct statfs fs;
    int failed = 0;

    printf("path=%s\n", path);
    if (lstat(path, &st) != 0) {
        failed = print_error("lstat", errno);
    } else if (S_ISLNK(st.st_mode)) {
        print_stat("lstat (symlink)", &st);
    }

    if (stat(path, &st) != 0) {
        failed = print_error("stat", errno);
    } else {
        print_stat("stat", &st);
    }

    if (statfs(path, &fs) != 0) {
        return print_error("statfs", errno);
    }

    printf("  statfs f_fsid=%08" PRIx32 ":%08" PRIx32
           " f_flags=0x%08" PRIx32 " f_fstypename=%.*s\n"
           "         f_mntonname=%.*s f_mntfromname=%.*s\n",
           (uint32_t)fs.f_fsid.val[0], (uint32_t)fs.f_fsid.val[1],
           (uint32_t)fs.f_flags,
           (int)sizeof(fs.f_fstypename), fs.f_fstypename,
           (int)sizeof(fs.f_mntonname), fs.f_mntonname,
           (int)sizeof(fs.f_mntfromname), fs.f_mntfromname);
    return failed;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s path [path ...]\n", argv[0]);
        return 2;
    }

    printf("uid=%ju euid=%ju gid=%ju egid=%ju\n",
           (uintmax_t)getuid(), (uintmax_t)geteuid(),
           (uintmax_t)getgid(), (uintmax_t)getegid());

    int failed = 0;
    for (int i = 1; i < argc; ++i) {
        failed |= inspect_path(argv[i]);
    }
    return failed;
}
