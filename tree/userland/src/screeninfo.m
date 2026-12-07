/*
 * screeninfo: the coordinate space the system thinks it has.
 *
 * The keyboard comes up wider than the panel -- shifted right, its last key
 * clipped -- which says something is telling iOS a screen size the framebuffer
 * does not have.  An iPhone X identity is 375 x 812 pt; this panel is 1080 x 2460
 * at three device pixels a point, so 360 x 820.  Fifteen points of difference is
 * exactly what a full-width keyboard shows as an overhang.
 *
 * So print every number that could be the source of that: UIScreen's bounds and
 * native bounds and their scales, UIDevice's model and identifier, and the
 * MobileGestalt answers for screen size and scale.  Which pair disagrees says
 * where the fix belongs.
 */
#import <UIKit/UIKit.h>
#include <dlfcn.h>

/*
 * MGCopyAnswer takes a CFStringRef, not a C string: passing a char * where a
 * CFString is expected returns nil without complaining, which is why the first
 * run printed a library address and then nothing.
 */
typedef CFTypeRef (*mg_copy_fn)(CFStringRef key);

int
main(int argc, char **argv)
{
	@autoreleasepool {
		(void) argc;
		(void) argv;
		setvbuf(stdout, NULL, _IONBF, 0);

		UIScreen *screen = [UIScreen mainScreen];
		CGRect bounds = [screen bounds];
		CGRect native = [screen nativeBounds];

		printf("UIScreen\n");
		printf("  bounds        %.1f x %.1f pt\n", bounds.size.width, bounds.size.height);
		printf("  nativeBounds  %.1f x %.1f px\n", native.size.width, native.size.height);
		printf("  scale         %.4f\n", [screen scale]);
		printf("  nativeScale   %.4f\n", [screen nativeScale]);

		UIDevice *dev = [UIDevice currentDevice];
		printf("\nUIDevice\n");
		printf("  name          %s\n", [[dev name] UTF8String]);
		printf("  model         %s\n", [[dev model] UTF8String]);
		printf("  systemName    %s\n", [[dev systemName] UTF8String]);
		printf("  systemVersion %s\n", [[dev systemVersion] UTF8String]);

		printf("\nMobileGestalt\n");
		void *mg = dlopen("/usr/lib/libMobileGestalt.dylib", RTLD_NOW);
		printf("  library       %p %s\n", mg, mg ? "" : dlerror());
		if (mg != NULL) {
			mg_copy_fn copy = (mg_copy_fn) dlsym(mg, "MGCopyAnswer");
			const char *keys[] = {
				"ProductType", "ProductVersion", "BuildVersion",
				"MainScreenWidth", "MainScreenHeight", "MainScreenScale",
				"ScreenDimensionsPreset", "DeviceSupportsUIScreenEdgeAntialiasing",
			};
			for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
				CFStringRef k = CFStringCreateWithCString(NULL, keys[i],
				    kCFStringEncodingUTF8);
				CFTypeRef v = (copy != NULL && k != NULL) ? copy(k) : NULL;
				printf("  %-42s %s\n", keys[i],
				    v != NULL ? [[(__bridge id) v description] UTF8String]
				    : "(nil)");
				if (v != NULL) {
					CFRelease(v);
				}
				if (k != NULL) {
					CFRelease(k);
				}
			}
		}

		printf("\nwindows\n");
		NSUInteger n = 0, i = 0;
		NSArray *scenes = [[[UIApplication sharedApplication] connectedScenes] allObjects];
		for (UIScene *sc in scenes) {
			if ([sc isKindOfClass:[UIWindowScene class]] == NO) {
				continue;
			}
			UIWindowScene *ws = (UIWindowScene *) sc;
			printf("  scene %lu: coordinateSpace %.1f x %.1f pt\n", (unsigned long) n++,
			    [ws coordinateSpace].bounds.size.width,
			    [ws coordinateSpace].bounds.size.height);
			(void) i;
		}
		return 0;
	}
}
