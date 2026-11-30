#ifndef _DARWIN_DRM_SYS_SYSINFO_H
#define _DARWIN_DRM_SYS_SYSINFO_H
#include <stdint.h>
#include <stddef.h>
#include <sys/sysctl.h>

struct sysinfo {
	unsigned long totalram;
	unsigned int mem_unit;
};

static inline int sysinfo(struct sysinfo *info)
{
	uint64_t mem = 4ull << 30;
	size_t len = sizeof(mem);
	if (sysctlbyname("hw.memsize", &mem, &len, NULL, 0) != 0 || mem == 0)
		mem = 4ull << 30;
	info->mem_unit = 4096u;
	info->totalram = (unsigned long)(mem / 4096ull);
	return 0;
}
#endif
