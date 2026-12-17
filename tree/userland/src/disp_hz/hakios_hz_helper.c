#include "hakios.mt6895_disp_hz.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif

static int write_persist_file(const char *path, uint32_t hz) {
    char tmp[256];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid()) < (int)sizeof(tmp)) {
        FILE *fp = fopen(tmp, "w");
        if (fp) {
            fprintf(fp, "%u\n", hz);
            int ok = (fclose(fp) == 0);
            (void)chmod(tmp, 0666);
            if (ok && rename(tmp, path) == 0) {
                (void)chmod(path, 0666);
                return 0;
            }
            (void)unlink(tmp);
        }
    }
    /* Fallback: overwrite existing 0666 persist file in-place (works for uid 501 even if dir is 0755) */
    FILE *fp = fopen(path, "w");
    if (!fp) return -2;
    fprintf(fp, "%u\n", hz);
    if (fclose(fp) != 0) return -3;
    (void)chmod(path, 0666);
    return 0;
}

static int read_persist_file(const char *path, uint32_t *out_hz) {
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    unsigned v = 0;
    int ok = (fscanf(fp, "%u", &v) == 1);
    fclose(fp);
    if (!ok || !mt6895_disp_hz_is_supported((uint32_t)v)) return -2;
    *out_hz = (uint32_t)v;
    return 0;
}

int main(int argc, char **argv) {
    const char *path = "/private/var/hakios/display_hz";
    if (argc < 2) {
        fprintf(stderr, "usage: hakios_hz_helper <get|set <60|90|120|144>|restore|temp <mC>>\n");
        return 2;
    }
    const char *cmd = argv[1];
    if (strcmp(cmd, "set") == 0) {
        if (argc < 3) return 2;
        char *end = NULL;
        unsigned long v = strtoul(argv[2], &end, 10);
        if (!end || *end != '\0' || !mt6895_disp_hz_is_supported((uint32_t)v)) {
            fprintf(stderr, "hakios_hz_helper: unsupported hz '%s' (want 60|90|120|144)\n", argv[2]);
            return 1;
        }
        uint32_t hz = (uint32_t)v;
#ifdef __APPLE__
        /* Commit kernel sysctl FIRST so uid 501 (Settings) always succeeds switching Hz */
        if (sysctlbyname("kern.hakios.display_hz", NULL, NULL, &hz, sizeof(hz)) != 0) {
            fprintf(stderr, "hakios_hz_helper: sysctl write %u failed (errno=%d)\n", hz, errno);
            return 1;
        }
        size_t len = sizeof(hz);
        (void)sysctlbyname("kern.hakios.display_hz", &hz, &len, NULL, 0);
#endif
        if (write_persist_file(path, hz) != 0) {
            fprintf(stderr, "hakios_hz_helper: warn: persist %s failed (errno=%d), kernel set %u OK\n", path, errno, hz);
        }
        printf("%u\n", hz);
        return 0;
    }
    if (strcmp(cmd, "get") == 0) {
        uint32_t hz = MT6895_HZ_60;
#ifdef __APPLE__
        size_t len = sizeof(hz);
        if (sysctlbyname("kern.hakios.display_hz", &hz, &len, NULL, 0) != 0) {
            (void)read_persist_file(path, &hz);
        }
#else
        (void)read_persist_file(path, &hz);
#endif
        printf("%u\n", hz);
        return 0;
    }
    if (strcmp(cmd, "restore") == 0) {
        uint32_t hz = MT6895_HZ_60;
        (void)read_persist_file(path, &hz);
#ifdef __APPLE__
        if (sysctlbyname("kern.hakios.display_hz", NULL, NULL, &hz, sizeof(hz)) != 0) {
            fprintf(stderr, "hakios_hz_helper: restore sysctl %u failed (errno=%d)\n", hz, errno);
            return 1;
        }
        size_t len = sizeof(hz);
        (void)sysctlbyname("kern.hakios.display_hz", &hz, &len, NULL, 0);
#endif
        printf("%u\n", hz);
        return 0;
    }
    if (strcmp(cmd, "temp") == 0 && argc >= 3) {
        int32_t mc = (int32_t)strtol(argv[2], NULL, 10);
#ifdef __APPLE__
        if (sysctlbyname("kern.hakios.disp_hz_temp_mc", NULL, NULL, &mc, sizeof(mc)) != 0) {
            fprintf(stderr, "hakios_hz_helper: temp sysctl %d failed (errno=%d)\n", mc, errno);
            return 1;
        }
#endif
        printf("%d\n", mc);
        return 0;
    }
    if (strcmp(cmd, "prep-dirs") == 0) {
        static const char *dirs[] = {
            "/private/var/hakios",
            "/var/jb",
            "/var/jb/Library",
            "/var/jb/Library/PreferenceBundles",
            "/var/jb/Library/PreferenceBundles/HakiOSDisplayHz.bundle",
            "/var/jb/usr",
            "/var/jb/usr/lib",
            "/var/jb/usr/lib/TweakInject",
        };
        for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
            if (mkdir(dirs[i], 0755) != 0 && errno != EEXIST) {
                fprintf(stderr, "mkdir %s failed errno=%d\n", dirs[i], errno);
                return 1;
            }
        }
        (void)chmod("/private/var/hakios", 0777);
        (void)chmod("/private/var/hakios/display_hz", 0666);
        puts("prep-dirs OK");
        return 0;
    }
    if (strcmp(cmd, "check-install") == 0) {
        static const char *files[] = {
            "/private/var/hakios/hakios_hz_helper",
            "/private/var/hakios/display_hz",
            "/var/jb/Library/PreferenceBundles/HakiOSDisplayHz.bundle/HakiOSDisplayHz",
            "/var/jb/Library/PreferenceBundles/HakiOSDisplayHz.bundle/Info.plist",
            "/var/jb/Library/PreferenceBundles/HakiOSDisplayHz.bundle/HakiOSDisplayHz.plist",
            "/var/jb/usr/lib/TweakInject/HakiOSDisplayHzPrefs.dylib",
            "/var/jb/usr/lib/TweakInject/HakiOSDisplayHzPrefs.plist",
        };
        int missing = 0;
        for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
            struct stat st;
            if (stat(files[i], &st) == 0) {
                printf("OK %7lld %04o %s\n", (long long)st.st_size, (unsigned)(st.st_mode & 07777), files[i]);
            } else {
                printf("MISSING %s (errno=%d)\n", files[i], errno);
                missing++;
            }
        }
        uint32_t phz = 0;
        if (read_persist_file(path, &phz) == 0) printf("persist_file=%u\n", phz);
        return missing ? 1 : 0;
    }
    return 2;
}
