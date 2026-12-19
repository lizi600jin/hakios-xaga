#include <stdio.h>
#include <string.h>
#include <sys/sysctl.h>
int main(int argc, char **argv) {
    char buf[512] = {0}; size_t len = sizeof(buf) - 1;
    if (sysctlbyname("kern.exec_inject", buf, &len, NULL, 0) != 0) { perror("read exec_inject"); return 1; }
    buf[len] = 0; printf("CUR(%zu): %s\n", len, buf);
    const char *entry = "/private/var/hakios/libvcpvt.dylib mediaserverd";
    if (argc > 1 && strcmp(argv[1], "show") == 0) return 0;
    if (strstr(buf, "libvcpvt.dylib") == NULL) {
        if (strlen(buf) + 1 + strlen(entry) + 1 >= sizeof(buf)) { printf("TOO LONG\n"); return 2; }
        if (len > 0) strcat(buf, ";");
        strcat(buf, entry);
        size_t n = strlen(buf) + 1;
        if (sysctlbyname("kern.exec_inject", NULL, NULL, buf, n) != 0) { perror("write exec_inject"); return 3; }
    }
    len = sizeof(buf)-1; memset(buf, 0, sizeof(buf));
    if (sysctlbyname("kern.exec_inject", buf, &len, NULL, 0) != 0) { perror("re-read"); return 4; }
    buf[len] = 0; printf("NEW(%zu): %s\n", len, buf);
    return 0;
}
