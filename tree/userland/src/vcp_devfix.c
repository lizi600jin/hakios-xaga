#include <stdio.h>
#include <sys/stat.h>
int main(int c,char**v){struct stat st;if(stat("/dev/hakios-vcp",&st)){perror("stat");return 1;}printf("mode=%o uid=%d gid=%d\n",st.st_mode&07777,st.st_uid,st.st_gid);if(c>1){int r=chmod("/dev/hakios-vcp",0666);perror("chmod");stat("/dev/hakios-vcp",&st);printf("after mode=%o uid=%d\n",st.st_mode&07777,st.st_uid);}return 0;}
