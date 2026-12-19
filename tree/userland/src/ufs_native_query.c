#include <errno.h>
#include <stdio.h>
#include <sys/sysctl.h>
#include <time.h>
static double now_ms(void){struct timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); return ts.tv_sec*1000.0+ts.tv_nsec/1e6;}
static void rs(const char *n){char b[1024]; size_t l=sizeof(b)-1; errno=0; int r=sysctlbyname(n,b,&l,NULL,0); if(r==0){b[l]=0; printf("%s = %s\n",n,b);} else printf("%s r=%d errno=%d\n",n,r,errno);}
static void ri(const char *n){int v=-999; size_t l=sizeof(v); errno=0; int r=sysctlbyname(n,&v,&l,NULL,0); printf("%s r=%d v=%d errno=%d\n",n,r,v,errno);}
int main(int argc,char**argv){
  rs("kern.version"); rs("kern.bootargs"); ri("kern.hakios.ufs_native"); rs("kern.hakios.ufs_native_fallbacks");
  const char *p=argc>1?argv[1]:"/private/var/hakios/test720_b2.mp4";
  double t=now_ms(); FILE*f=fopen(p,"rb"); size_t tot=0; if(f){unsigned char b[65536]; size_t n; while((n=fread(b,1,sizeof b,f))>0) tot+=n; fclose(f);} double dt=now_ms()-t;
  printf("raw_read %zu bytes %.1fms (%.1f KB/s)\n",tot,dt,tot/1024.0/(dt/1000.0));
  return 0;
}
