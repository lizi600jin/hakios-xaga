/*
 * appreg — put an application on the home screen without going through
 * installd.
 *
 * installd is what normally writes a bundle into LaunchServices, and it does so
 * only after libmis has validated Apple's certificate chain -- which an ad-hoc
 * signature never satisfies.  This asks LaunchServices directly instead:
 *
 *   @interface LSApplicationWorkspace : NSObject
 *   + (instancetype)defaultWorkspace;
 *   - (BOOL)registerApplicationDictionary:(NSDictionary *)dict;
 *
 * which is what uicache does.  Its purpose here is to answer one question: if
 * the bundle is registered by hand, does everything after LaunchServices work --
 * SpringBoard drawing an icon, RunningBoard starting the process,
 * containermanagerd making its container, UIKit and Metal coming up?  If it
 * does, the only thing missing from a real install is the signature check, and
 * that is a hook of about fifty lines.
 *
 * The dictionary wants, at least:
 *   ApplicationType      "System" for a bundle under /private/var/Applications
 *   CFBundleIdentifier   from the bundle's Info.plist
 *   Path                 absolute path of the .app
 *   CFBundleExecutable, CFBundleName, CFBundleVersion, CFBundleShortVersionString
 *   IsDeletable          NO
 *
 * The server checks the peer's entitlement
 * com.apple.lsapplicationworkspace.rebuildappdatabases (through the same code
 * path as lsrebuild, and answers -54 without it); an ad-hoc signature carries
 * it when ldid is given the plist.
 */
#import <Foundation/Foundation.h>
#import <CoreServices/CoreServices.h>
#import <dlfcn.h>

@interface LSApplicationWorkspace : NSObject
+ (instancetype)defaultWorkspace;
- (BOOL)registerApplicationDictionary:(NSDictionary *)dict;
- (BOOL)unregisterApplication:(NSURL *)url;
@end

/*
 * Pass a value through as-is.  An earlier version stringified only NSString and
 * NSNumber, which silently dropped the arrays a registration needs --
 * UIDeviceFamily and CFBundleSupportedPlatforms among them -- and LaunchServices
 * will not show an app whose device family it cannot read.
 */
static id plistValue(NSDictionary *info, NSString *key)
{
	id v = [info objectForKey:key];

	if (v == nil) {
		return nil;
	}
	if ([v isKindOfClass:[NSString class]] || [v isKindOfClass:[NSNumber class]] ||
	    [v isKindOfClass:[NSArray class]] || [v isKindOfClass:[NSDictionary class]]) {
		return v;
	}
	return [v description];
}

int
main(int argc, char **argv)
{
	@autoreleasepool {
		setvbuf(stdout, NULL, _IONBF, 0);
		printf("appreg: uid %d euid %d\n", getuid(), geteuid());

		if (argc < 2) {
			printf("usage: appreg <path to .app>\n");
			return 2;
		}
		NSString *path = [NSString stringWithUTF8String:argv[1]];
		NSString *infoPath = [path stringByAppendingPathComponent:@"Info.plist"];
		NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:infoPath];

		if (info == nil) {
			printf("appreg: cannot read %s\n", [infoPath UTF8String]);
			return 2;
		}

		NSString *ident = (NSString *)plistValue(info, @"CFBundleIdentifier");
		NSString *exec = (NSString *)plistValue(info, @"CFBundleExecutable");

		printf("appreg: %s\n", [ident UTF8String]);
		printf("appreg: executable %s\n", [exec UTF8String]);

		if (ident == nil || exec == nil) {
			printf("appreg: Info.plist lacks CFBundleIdentifier or CFBundleExecutable\n");
			return 2;
		}

		/*
		 * The class lives in LaunchServices.framework, which nothing has
		 * loaded yet in a plain command-line process: NSClassFromString finds
		 * only what dyld has already brought in.  lsrebuild happens to work
		 * without this because its first call goes through a CoreServices
		 * entry point that loads the framework; registerApplicationDictionary:
		 * is not reached that way, so the image is opened by hand.
		 */
		Class cls = NSClassFromString(@"LSApplicationWorkspace");
		if (cls == Nil) {
			void *h = dlopen("/System/Library/Frameworks/LaunchServices.framework/LaunchServices", RTLD_NOW);
			if (h == NULL) {
				h = dlopen("/System/Library/PrivateFrameworks/LaunchServices.framework/LaunchServices", RTLD_NOW);
			}
			printf("appreg: dlopen LaunchServices -> %p %s\n", h, h ? "" : dlerror());
			cls = NSClassFromString(@"LSApplicationWorkspace");
		}
		if (cls == Nil) {
			printf("appreg: LSApplicationWorkspace is not in this process\n");
			return 2;
		}
		id ws = [cls defaultWorkspace];
		if (ws == nil) {
			printf("appreg: +defaultWorkspace returned nil\n");
			return 2;
		}

		NSMutableDictionary *d = [NSMutableDictionary dictionary];
		[d setObject:@"System" forKey:@"ApplicationType"];
		[d setObject:ident forKey:@"CFBundleIdentifier"];
		[d setObject:path forKey:@"Path"];
		[d setObject:exec forKey:@"CFBundleExecutable"];
		[d setObject:[NSNumber numberWithBool:NO] forKey:@"IsDeletable"];
		for (NSString *k in @[@"CFBundleName", @"CFBundleDisplayName", @"CFBundleVersion",
		    @"CFBundleShortVersionString", @"CFBundlePackageType", @"MinimumOSVersion",
		    @"CFBundleSupportedPlatforms", @"UIDeviceFamily", @"LSRequiresIPhoneOS",
		    @"CFBundleIconFiles", @"CFBundleIcons", @"CFBundleIcons~ipad",
		    @"CFBundleDevelopmentRegion", @"DTPlatformName", @"DTSDKName"]) {
			id v = plistValue(info, k);
			if (v != nil) {
				[d setObject:v forKey:k];
			}
		}
		/*
		 * No SBAppTags.  SpringBoard reads that key as a set of conditions an app
		 * must satisfy -- "hidden", or a MobileGestalt capability name -- not as a
		 * label to carry, so a bundle id there matches nothing and the icon is
		 * dropped.  That is what kept HelloHakios off the home screen even though
		 * _LSRegisterNode had written it into the csstore.
		 *
		 * The device family belongs in UIDeviceFamily, which comes through from
		 * Info.plist above; a fallback is set here in case the bundle omits it.
		 */
		if ([d objectForKey:@"UIDeviceFamily"] == nil) {
			[d setObject:[NSArray arrayWithObject:[NSNumber numberWithInt:1]]
			    forKey:@"UIDeviceFamily"];
		}
		if ([d objectForKey:@"CFBundleSupportedPlatforms"] == nil) {
			[d setObject:[NSArray arrayWithObject:@"iPhoneOS"]
			    forKey:@"CFBundleSupportedPlatforms"];
		}

		printf("appreg: registering...\n");
		BOOL ok = [ws registerApplicationDictionary:d];
		printf("appreg: registerApplicationDictionary -> %d\n", (int) ok);

		/*
		 * lsd writes its store on a one-second debounce (armSaveTimerIfNecessary:
		 * databaseSaveInterval 1.0s, databaseSaveLatency 0.5s), so the file is not
		 * necessarily on disk the instant the XPC returns.
		 */
		(void) sleep(2);

		Class proxyCls = NSClassFromString(@"LSApplicationProxy");
		if (proxyCls != Nil) {
			id proxy = [proxyCls applicationProxyForIdentifier:ident];
			printf("appreg: proxy %s\n", proxy ? "found" : "NIL");
			if (proxy != nil) {
				printf("appreg:   bundleURL   %s\n",
				    [[[proxy bundleURL] path] UTF8String]);
				printf("appreg:   type        %s\n",
				    [[proxy applicationType] UTF8String]);
				printf("appreg:   appTags     %s\n",
				    [[[proxy appTags] description] UTF8String]);
				printf("appreg:   installed   %d\n", (int) [proxy isInstalled]);
			}
		} else {
			printf("appreg: LSApplicationProxy is not in this process\n");
		}

		NSUInteger total = 0;
		if ([ws respondsToSelector:@selector(allInstalledApplications)]) {
			NSArray *all = [ws allInstalledApplications];
			total = [all count];
			printf("appreg: allInstalledApplications -> %lu\n", (unsigned long) total);
			BOOL seen = NO;
			for (id p in all) {
				if ([[p bundleIdentifier] isEqualToString:ident] == NO) {
					continue;
				}
				seen = YES;
				printf("appreg:   in the list: %s\n",
				    [[[p bundleURL] path] UTF8String]);
			}
			printf("appreg: %s in the list\n", seen ? "IS" : "NOT");
		}
		return ok ? 0 : 1;
	}
}
