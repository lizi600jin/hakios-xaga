#include <stdio.h>
#include <sys/sysctl.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdlib.h>

int main(void){
    printf("uid=%d euid=%d\n", getuid(), geteuid());
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_ALL, 0};
    size_t len=0;
    if (sysctl(mib,4,NULL,&len,NULL,0)==0) {
        struct kinfo_proc *ps = malloc(len); 
        if (sysctl(mib,4,ps,&len,NULL,0)==0) {
            int n = len / sizeof(struct kinfo_proc);
            printf("procs=%d\n", n);
            for (int i=0;i<n;i++) printf("pid=%d ppid=%d comm=%s\n", ps[i].kp_proc.p_pid, ps[i].kp_eproc.e_ppid, ps[i].kp_proc.p_comm);
        } else printf("sysctl2 err %d %s\n", errno, strerror(errno));
    } else printf("sysctl1 err %d %s\n", errno, strerror(errno));
    const char *paths[] = {"/", "/usr/libexec", "/System/Library/VideoCodecs", "/System/Library/VideoCodecs/H264SW.videocodec", "/private/var/hakios", NULL};
    for (int i=0; paths[i]; i++) {
        struct stat st; int r=stat(paths[i], &st);
        printf("stat %s r=%d errno=%d mode=%o uid=%d size=%lld\n", paths[i], r, errno, r?0:st.st_mode, r?0:st.st_uid, r?0:(long long)st.st_size);
        printf("  access W_OK=%d errno=%d\n", access(paths[i], W_OK), errno);
    }
    return 0;
}
