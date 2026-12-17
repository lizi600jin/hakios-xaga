/*
 * The IOKit half of drivers/core/hakios.stubs.c: what the rest of the kernel calls in a driver that is left out of it,
 * for the calls that are C++ (docs/drivers-config.md).
 */
#include "MiniIOSurface.h"

#ifndef HAKIOS_ADRENO
/* the display's driver asks whether the GPU is done with a surface before it shows it: with no Adreno, only the Mali can say */
bool
MiniIOSurfaceDrawn(MiniIOSurface * surface, uint64_t milliseconds)
{
	return hakios_mali_surface_drawn(surface, milliseconds);
}
#endif

#if !defined(HAKIOS_MALI) && !defined(HAKIOS_MALI610)
/* no Mali: none of its jobs draws into a surface */
bool
hakios_mali_surface_drawn(__unused MiniIOSurface * surface, __unused uint64_t milliseconds)
{
	return true;
}

void
hakios_mali_surface_snapshot_fences(__unused MiniIOSurface * surface, struct minisurf_mali_snap * snap)
{
	if (snap != NULL) {
		snap->count = 0u;
		snap->content_error = false;
	}
}

void
hakios_mali_surface_drop_snapshot(struct minisurf_mali_snap * snap)
{
	if (snap != NULL) {
		snap->count = 0u;
		snap->content_error = false;
	}
}

bool
hakios_mali_surface_wait_snapshot(__unused MiniIOSurface * surface, struct minisurf_mali_snap * snap,
    __unused uint64_t milliseconds)
{
	if (snap != NULL) {
		snap->count = 0u;
		snap->content_error = false;
	}
	return true;
}
#endif
