/*
 * installipa: install an .ipa or .app through installd.
 *
 * The path this replaces -- copying a bundle to /private/var/Applications and
 * registering it with LaunchServices -- puts an icon on the home screen, but the
 * app gets no container, no MobileInstallation record and no writable data
 * directory.  This talks to installd instead, so the install is the real thing:
 * a container under Containers/Bundle/Application, metadata, and an uninstall
 * that works.
 *
 * Two things had to be right, and both were wrong first.
 *
 * The entry point takes nine arguments, not three.  Its opening instructions
 * retain x0, x1, x3, x4 and the stack argument, so an older declaration with
 * three parameters left five registers holding whatever happened to be there and
 * the process died inside objc_retain before any XPC was sent -- the daemon never
 * logged a request, and the kernel's "Corpse allowed" line read like a clean exit
 * because hakid reported only the high byte of the wait status.  The seven
 * argument wrapper below builds the MIAppIdentity itself, so it is used instead:
 *
 *   BOOL MobileInstallationInstallForInstallCoordinationWithError(
 *       NSURL *url, NSUInteger domain, MIInstallOptions *options,
 *       dispatch_queue_t queue, NSDictionary **outResult,
 *       NSDictionary **outExtendedInfo, NSError **outError);
 *
 * And the caller needs com.apple.private.mobileinstall.allowedSPI to contain
 * "InstallForInstallCoordination" -- "Install" alone is a different capability --
 * plus "InstallLocalProvisioned" when options.allowLocalProvisioned is set.
 *
 * What this cannot install is an App Store IPA.  Those are FairPlay-encrypted
 * (LC_ENCRYPTION_INFO cryptid=1) and are decrypted per page at run time by the
 * kernel's FairPlay pager with fairplayd and the bundle's SC_Info/*.sinf; the key
 * comes from Apple hardware this machine does not have.  Only unencrypted
 * bundles can run here, so an .ipa has to be one built here or decrypted
 * elsewhere.
 *
 *   installipa <path to .ipa or .app>
 */
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <objc/runtime.h>
#include <spawn.h>
#include <sys/wait.h>
#include <errno.h>
#include <string.h>

extern char **environ;

/*
 * The seven argument wrapper.  MIInstallOptions and MIAppIdentity are declared
 * by name only: their headers are in no SDK here, and everything used is a
 * property whose type miprobe confirmed at run time.
 */
@interface MIInstallOptions : NSObject
@property (nonatomic, copy) NSString *bundleIdentifier;
@property (nonatomic, copy) NSString *personaUniqueString;
@property (nonatomic) BOOL developerInstall;
@property (nonatomic) BOOL systemAppInstall;
@property (nonatomic) BOOL userInitiated;
@property (nonatomic) BOOL allowLocalProvisioned;
@property (nonatomic) BOOL skipWatchAppInstall;
@property (nonatomic) BOOL skipBlacklist;
@property (nonatomic) NSUInteger installTargetType;
@property (nonatomic, readonly) NSDictionary *legacyOptionsDictionary;
- (instancetype)initWithLegacyOptionsDictionary:(NSDictionary *)dict;
@end

typedef BOOL (*install_fn)(NSURL *url, NSUInteger domain, id options,
    dispatch_queue_t queue, NSDictionary **outResult,
    NSDictionary **outExtendedInfo, NSError **outError);

#define DOMAIN_USER  2   /* _MIIsValidInstallationDomain accepts 1..3 */

static NSString *decode(NSString *s)
{
	return [s stringByReplacingOccurrencesOfString:@"%20" withString:@" "];
}

int
main(int argc, char **argv)
{
	@autoreleasepool {
		setvbuf(stdout, NULL, _IONBF, 0);

		if (argc < 2) {
			fprintf(stderr, "usage: installipa <path to .ipa or .app>\n");
			return 2;
		}
		NSString *path = decode([NSString stringWithUTF8String:argv[1]]);
		NSFileManager *fm = [NSFileManager defaultManager];

		if ([fm fileExistsAtPath:path] == NO) {
			fprintf(stderr, "installipa: %s does not exist\n", [path UTF8String]);
			return 2;
		}

		BOOL isIPA = [[path pathExtension] isEqualToString:@"ipa"];

		/*
		 * installd unpacks an .ipa itself, through libParallelCompression; there
		 * is no unzip, ditto, tar or gzip on this system to do it here anyway.
		 * For an .app the identifier has to come from its own plist, because
		 * options.bundleIdentifier must be set and must match.
		 */
		NSString *ident = nil;

		if (isIPA == NO) {
			NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:
			    [path stringByAppendingPathComponent:@"Info.plist"]];
			ident = [info objectForKey:@"CFBundleIdentifier"];
			if (ident == nil) {
				fprintf(stderr, "installipa: %s has no CFBundleIdentifier\n",
				    [path UTF8String]);
				return 2;
			}
		} else {
			/*
			 * For an .ipa the bundle is inside, so the identifier is not known
			 * until it is unpacked.  installd wants it in the options, so the
			 * archive is read here just far enough to find it: the payload
			 * Info.plist is the only place it appears.
			 */
			fprintf(stderr, "installipa: an .ipa needs its identifier up front;"
			    " unpack it on the host and pass the .app instead\n");
			return 2;
		}

		printf("installipa: %s at %s\n", [ident UTF8String], [path UTF8String]);

		void *handle = dlopen("/System/Library/PrivateFrameworks/"
		    "MobileInstallation.framework/MobileInstallation", RTLD_NOW);
		printf("installipa: dlopen MobileInstallation -> %p %s\n", handle,
		    handle != NULL ? "" : dlerror());
		install_fn install = (install_fn) dlsym(handle,
		    "MobileInstallationInstallForInstallCoordinationWithError");
		printf("installipa: InstallForInstallCoordination -> %p\n", install);
		if (install == NULL) {
			fprintf(stderr, "installipa: entry point missing\n");
			return 3;
		}

		Class optCls = objc_getClass("MIInstallOptions");
		if (optCls == Nil) {
			fprintf(stderr, "installipa: MIInstallOptions is not there\n");
			return 3;
		}

		/*
		 * -initWithLegacyOptionsDictionary:, not -init plus setters.  The daemon
		 * reads the options off the wire as the legacy dictionary -- the property
		 * is readonly and the setters only fill the object on this side -- so an
		 * object built with setters arrives with nothing in it and installd
		 * answers "Caller did not supply bundle identifer in install options".
		 */
		NSDictionary *legacy = [NSDictionary dictionaryWithObjectsAndKeys:
		    ident, @"ApplicationIdentifier",
		    ident, @"CFBundleIdentifier",
		    [NSNumber numberWithBool:YES], @"IsUserInitiated",
		    [NSNumber numberWithBool:YES], @"DeveloperInstall",
		    [NSNumber numberWithBool:YES], @"AllowLocalProvisioned",
		    @"Developer", @"PackageType",
		    nil];

		id options = [[optCls alloc] initWithLegacyOptionsDictionary:legacy];

		printf("installipa: options bundleIdentifier %s\n",
		    [[options bundleIdentifier] UTF8String]);
		printf("installipa: options developerInstall %d userInitiated %d\n",
		    (int) [options isDeveloperInstall], (int) [options isUserInitiated]);

		NSDictionary *result = nil, *extended = nil;
		NSError *error = nil;

		printf("installipa: installing...\n");
		BOOL ok = install([NSURL fileURLWithPath:path isDirectory:YES],
		    DOMAIN_USER, options, NULL, &result, &extended, &error);

		printf("installipa: %s\n", ok ? "ok" : "refused");
		if (result != nil) {
			printf("installipa: result %s\n",
			    [[result description] UTF8String]);
		}
		if (error != nil) {
			printf("installipa: error %s (%ld)\n",
			    [[error localizedDescription] UTF8String],
			    (long) [error code]);
			return 1;
		}
		return ok ? 0 : 1;
	}
}
