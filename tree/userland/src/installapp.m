/*
 * installapp: copy a bundle to /private/var/Applications and register it.
 *
 * This is the path that works, and it is not a stand-in for something better: the
 * app appears on the home screen, launches, draws, and is still there after a
 * reboot, because LaunchServices keeps it in its own csstore.  What it is not is
 * an installd install -- there is no container of its own, no
 * .com.apple.mobile_container_manager metadata, and no record in
 * MobileInstallation's database, so the app has no writable data directory yet.
 *
 * Everything here was established by hand first; docs/storage/APP-INSTALL.md has
 * the reasoning.  In short:
 *
 *   - the bundle belongs to mobile (501), because the process SpringBoard starts
 *     runs as mobile and has to read its own executable
 *   - the executable is 0755, the plist 0644
 *   - SBAppTags must not be set, or SpringBoard filters the icon out
 *   - UIDeviceFamily and CFBundleSupportedPlatforms must arrive as arrays
 *
 *   installapp <path to .app>
 *
 * The bundle is expected to be unpacked already.  This system has no unzip, no
 * ditto, no tar and no gzip, so an .ipa has to be expanded on the host first.
 */
#import <Foundation/Foundation.h>
#include <sys/stat.h>
#include <spawn.h>
#include <sys/wait.h>
#include <errno.h>
#include <string.h>

extern char **environ;

#define DEST_DIR  @"/private/var/Applications"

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
			fprintf(stderr, "usage: installapp <path to .app>\n");
			return 2;
		}
		NSString *src = decode([NSString stringWithUTF8String:argv[1]]);
		NSFileManager *fm = [NSFileManager defaultManager];

		if ([fm fileExistsAtPath:src] == NO) {
			fprintf(stderr, "installapp: %s does not exist\n", [src UTF8String]);
			return 2;
		}

		NSDictionary *info = [NSDictionary dictionaryWithContentsOfFile:
		    [src stringByAppendingPathComponent:@"Info.plist"]];
		NSString *ident = [info objectForKey:@"CFBundleIdentifier"];
		NSString *execName = [info objectForKey:@"CFBundleExecutable"];

		if (ident == nil || execName == nil) {
			fprintf(stderr, "installapp: %s needs CFBundleIdentifier and"
			    " CFBundleExecutable\n", [src UTF8String]);
			return 2;
		}

		NSString *dst = [DEST_DIR stringByAppendingPathComponent:
		    [src lastPathComponent]];
		printf("installapp: %s\n  from %s\n  to   %s\n",
		    [ident UTF8String], [src UTF8String], [dst UTF8String]);

		[fm createDirectoryAtPath:DEST_DIR withIntermediateDirectories:YES
		    attributes:nil error:NULL];
		[fm removeItemAtPath:dst error:NULL];
		NSError *error = nil;

		if ([fm copyItemAtPath:src toPath:dst error:&error] == NO) {
			fprintf(stderr, "installapp: cannot copy: %s\n",
			    [[error localizedDescription] UTF8String]);
			return 1;
		}

		/*
		 * Ownership, not just permissions: the executable has to be readable by
		 * mobile, and a file created here is root's.
		 */
		NSDictionary *owner = [NSDictionary dictionaryWithObjectsAndKeys:
		    [NSNumber numberWithInt:501], NSFileOwnerAccountID,
		    [NSNumber numberWithInt:501], NSFileGroupOwnerAccountID, nil];
		NSArray *tree = [fm subpathsAtPath:dst];

		[fm setAttributes:owner ofItemAtPath:dst error:NULL];
		for (NSString *rel in tree) {
			NSString *full = [dst stringByAppendingPathComponent:rel];
			[fm setAttributes:owner ofItemAtPath:full error:NULL];
		}

		NSString *exePath = [dst stringByAppendingPathComponent:execName];
		NSDictionary *execAttrs = [NSDictionary dictionaryWithObjectsAndKeys:
		    [NSNumber numberWithShort:0755], NSFilePosixPermissions, nil];
		NSDictionary *dataAttrs = [NSDictionary dictionaryWithObjectsAndKeys:
		    [NSNumber numberWithShort:0644], NSFilePosixPermissions, nil];

		[fm setAttributes:execAttrs ofItemAtPath:exePath error:NULL];
		[fm setAttributes:dataAttrs ofItemAtPath:
		    [dst stringByAppendingPathComponent:@"Info.plist"] error:NULL];

		printf("installapp: owner 501:501, %s 0755\n", [execName UTF8String]);

		/* hand it to LaunchServices, which is what draws the icon */
		pid_t pid;
		char *args[] = { (char *) "/redwood/bin/appreg",
		    (char *) [dst UTF8String], NULL };
		int status = 0;

		if (posix_spawn(&pid, "/redwood/bin/appreg", NULL, NULL, args, NULL) != 0) {
			fprintf(stderr, "installapp: cannot run appreg: %s\n",
			    strerror(errno));
			return 1;
		}
		(void) waitpid(pid, &status, 0);

		if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
			printf("installapp: registered; restart SpringBoard for the icon\n");
			return 0;
		}
		fprintf(stderr, "installapp: appreg did not report success\n");
		return 1;
	}
}
