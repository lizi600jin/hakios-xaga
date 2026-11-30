/*
 * HakiosMetalBridge_stub.m -- stands in for the bridge when the bundle is built without it.
 *
 * It exports the same symbols as `tools/mk-m2v.sh`'s static library (see HakiosMetalBridge.h) and
 * answers *honestly*: no device, and the reason visible through the functions the plug-in logs.
 * `build-bundle.sh` links either this file or the real `libnative_metal_bridge.a`; a bundle built
 * with this stub still loads, reports "stub build" and lets Metal fall back -- it never pretends to
 * have a device.
 *
 * Not compiled here (no clang, no SDK).
 */
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "HakiosMetalBridge.h"

static char g_problem[256];
static unsigned g_problems;
static void (*g_console)(const char *);
void (*native_bridge_metal_problem_hook)(const char *);

static void
stub_note(const char *text)
{
	if (g_problems == 0)
		snprintf(g_problem, sizeof g_problem, "%s", text);
	g_problems++;
	if (g_console != NULL)
		g_console(text);
}

id
native_bridge_metal_open(const char *loader, const char *cache, uint64_t registryID,
    void (*missing)(const char *, const char *))
{
	(void)cache;
	(void)registryID;
	(void)missing;
	char text[192];
	const char *why = "stub build: no bridge was linked";

	if (loader == NULL || loader[0] == '\0')
		why = "no dylib path";
	else if (access(loader, R_OK) != 0)
		why = "the dylib beside the bundle is not readable";
	snprintf(text, sizeof text, "native_bridge_metal_open: %s (%s)", why, loader ? loader : "?");
	stub_note(text);
	if (native_bridge_metal_problem_hook != NULL)
		native_bridge_metal_problem_hook(text);
	return nil;
}

id
native_bridge_metal_library_with_air(const void *bytes, size_t length)
{
	(void)bytes;
	(void)length;
	stub_note("native_bridge_metal_library_with_air: stub build");
	return nil;
}

size_t
native_bridge_metal_status(char *out, size_t size)
{
	if (out == NULL || size == 0)
		return 0;
	snprintf(out, size, "stub build (no metal2vulkan bridge linked), %u problem%s", g_problems,
	    g_problems == 1 ? "" : "s");
	return strlen(out);
}

size_t
native_bridge_metal_formats(char *out, size_t size)
{
	if (out == NULL || size == 0)
		return 0;
	snprintf(out, size, "none (stub)");
	return strlen(out);
}

void
native_bridge_metal_set_console(void (*console)(const char *))
{
	g_console = console;
}

uint64_t
native_bridge_metal_first_problem(char *out, size_t size)
{
	if (out != NULL && size != 0)
		snprintf(out, size, "%s", g_problem);
	return g_problems;
}
