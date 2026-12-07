/*
 * miprobe: what MobileInstallation's classes actually look like at run time.
 *
 * Its headers are not in any SDK here, and the selectors are what an installer
 * has to call, so the classes are asked directly: MIInstallOptions and
 * MIAppIdentity, their properties, and whether the two install entry points are
 * reachable under the names the binary exports.
 */
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <objc/runtime.h>

static void
describe(const char *name)
{
	Class cls = objc_getClass(name);

	printf("\n== %s ==\n", name);
	if (cls == Nil) {
		printf("  not present\n");
		return;
	}
	printf("  superclass %s\n", class_getName(class_getSuperclass(cls)));

	unsigned int n = 0, i;
	objc_property_t *props = class_copyPropertyList(cls, &n);

	printf("  properties (%u):\n", n);
	for (i = 0; i < n; i++) {
		printf("    %-28s %s\n", property_getName(props[i]),
		    property_getAttributes(props[i]));
	}
	if (props != NULL) {
		free(props);
	}

	Method *methods = class_copyMethodList(cls, &n);
	printf("  instance methods (%u):\n", n);
	for (i = 0; i < n && i < 40; i++) {
		printf("    -%s\n", sel_getName(method_getName(methods[i])));
	}
	if (methods != NULL) {
		free(methods);
	}

	Method *cmethods = class_copyMethodList(object_getClass(cls), &n);
	printf("  class methods (%u):\n", n);
	for (i = 0; i < n && i < 20; i++) {
		printf("    +%s\n", sel_getName(method_getName(cmethods[i])));
	}
	if (cmethods != NULL) {
		free(cmethods);
	}
}

int
main(int argc, char **argv)
{
	@autoreleasepool {
		(void) argc;
		(void) argv;
		setvbuf(stdout, NULL, _IONBF, 0);

		void *h = dlopen("/System/Library/PrivateFrameworks/"
		    "MobileInstallation.framework/MobileInstallation", RTLD_NOW);
		printf("dlopen MobileInstallation -> %p %s\n", h, h ? "" : dlerror());

		const char *names[] = { "MIInstallOptions", "MIAppIdentity",
		    "MIInstallable", "MIClientConnection" };
		for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
			describe(names[i]);
		}

		const char *syms[] = {
			"MobileInstallationInstallForInstallCoordinationWithError",
			"MobileInstallationInstallApplicationWithIdentityWithError",
		};
		printf("\n== symbols ==\n");
		for (unsigned i = 0; i < sizeof(syms) / sizeof(syms[0]); i++) {
			printf("  %-58s %p\n", syms[i], dlsym(h, syms[i]));
		}
		return 0;
	}
}
