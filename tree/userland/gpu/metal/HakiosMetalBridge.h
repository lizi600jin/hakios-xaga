/*
 * HakiosMetalBridge.h -- the plug-in's only door into the Metal front end.
 *
 * These are the *real* entry points of Ken-u/MaliMetal's bridge
 * (`metal-plugin/frontend/bridge/NativeMetalBridge.h` and
 * `metal-plugin/frontend/NativeBridgeMetalFrontend.h`, both MIT, @ ed4d5496), which is what
 * `tools/mk-m2v.sh` builds and what the bundle links. The earlier `hk_metal_open(...)` spelling is
 * gone: nothing implemented it, and a plug-in that calls a symbol no library exports fails at load
 * time, not at first use.
 *
 * Not compiled here: this host has no clang and no iPhoneOS SDK. Signatures are copied verbatim from
 * the pinned upstream header -- re-check them against the checkout `mk-m2v.sh` produces before the
 * first device run.
 */
#ifndef HAKIOS_METAL_BRIDGE_H
#define HAKIOS_METAL_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __OBJC__
#import <Foundation/Foundation.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __OBJC__
/*
 * Opens the process's one device:
 *   loader      "libvulkan_panfrost.dylib" (exports vkGetInstanceProcAddr; there is no Vulkan loader)
 *   cache       a writable shader-cache directory
 *   registryID  the accelerator service's registry entry id (logs/identity only)
 *   missing     told the class and selector of every unimplemented call; may be NULL
 * Returns a device object that answers MTLDevice / MTLDeviceSPI, or nil (the bridge logs why).
 */
id native_bridge_metal_open(const char *loader, const char *cache, uint64_t registryID,
    void (*missing)(const char *, const char *));

/* Bare AIR bitcode as a library (only the bridge's own fixtures; Metal itself takes metallibs). */
id native_bridge_metal_library_with_air(const void *bytes, size_t length);
#endif

/* One line of runtime status (commits/failures, pipelines, refusals) and of the formats asked for. */
size_t native_bridge_metal_status(char *out, size_t size);
size_t native_bridge_metal_formats(char *out, size_t size);

/* Where the front end writes its problems: NULL for nowhere. */
void native_bridge_metal_set_console(void (*console)(const char *));

/* The process's first problem into out; returns how many problems there were. */
uint64_t native_bridge_metal_first_problem(char *out, size_t size);

/* Called once, on the thread that hit it, with the first problem's text; NULL = not called. */
extern void (*native_bridge_metal_problem_hook)(const char *);

#ifdef __cplusplus
}
#endif

#endif /* HAKIOS_METAL_BRIDGE_H */
