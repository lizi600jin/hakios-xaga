/*
 * Set UIStatusBarVisualProviderClassName in the com.apple.UIKit suite, through
 * CFPreferences so cfprefsd sees the change rather than a file written behind its
 * back. iOS has no `defaults` binary on this system, and a plist written straight
 * to disk would be overwritten the first time a process saves that suite.
 *
 *   setukit                    print what the suite holds now
 *   setukit <class>            set the key and synchronise
 *   setukit --clear            remove the key
 */
#import <Foundation/Foundation.h>
#import <CoreFoundation/CoreFoundation.h>
#include <pwd.h>
#include <unistd.h>

static CFStringRef const kSuite = CFSTR("com.apple.UIKit");
static CFStringRef const kKey   = CFSTR("UIStatusBarVisualProviderClassName");

int
main(int argc, char **argv)
{
	CFStringRef app = kSuite;

	/*
	 * SpringBoard runs as mobile, so the suite has to be written in mobile's
	 * preference file. hakid hands us root, and CFPreferences goes by the
	 * effective user: drop to mobile first or the value lands in
	 * /private/var/root/Library/Preferences where UIKit never looks. --stay-root
	 * is for inspecting what a root-owned file already holds.
	 */
	bool stayRoot = false;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--stay-root") == 0) {
			stayRoot = true;
			argv[i] = argv[0];
			argc--;
		}
	}
	if (!stayRoot) {
		struct passwd *pw = getpwnam("mobile");

		if (pw == NULL) {
			fprintf(stderr, "setukit: no such user: mobile\n");
			return 2;
		}
		if (setuid(pw->pw_uid) != 0) {
			fprintf(stderr, "setukit: setuid(%u) failed: %s\n", pw->pw_uid, strerror(errno));
			return 2;
		}
	}

	if (argc >= 2 && strcmp(argv[1], "--clear") == 0) {
		CFPreferencesSetValue(kKey, NULL, app, kCFPreferencesCurrentUser,
		    kCFPreferencesAnyHost);
		Boolean ok = CFPreferencesSynchronize(app, kCFPreferencesCurrentUser,
		    kCFPreferencesAnyHost);
		printf("setukit: removed the key (%s)\n", ok ? "synchronised" : "sync FAILED");
		return ok ? 0 : 1;
	}
	if (argc >= 2) {
		CFStringRef value = CFStringCreateWithCString(kCFAllocatorDefault, argv[1],
		    kCFStringEncodingUTF8);

		CFPreferencesSetValue(kKey, value, app, kCFPreferencesCurrentUser,
		    kCFPreferencesAnyHost);
		Boolean ok = CFPreferencesSynchronize(app, kCFPreferencesCurrentUser,
		    kCFPreferencesAnyHost);
		printf("setukit: %s = %s (%s)\n", "UIStatusBarVisualProviderClassName",
		    argv[1], ok ? "synchronised" : "sync FAILED");
		CFRelease(value);
		return ok ? 0 : 1;
	}

	/* read back */
	CFStringRef now = (CFStringRef)CFPreferencesCopyValue(kKey, app,
	    kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
	char buf[256];

	if (now != NULL && CFGetTypeID(now) == CFStringGetTypeID() &&
	    CFStringGetCString(now, buf, sizeof(buf), kCFStringEncodingUTF8)) {
		printf("setukit: currently \"%s\"\n", buf);
	} else {
		printf("setukit: the key is not set\n");
	}
	if (now != NULL) {
		CFRelease(now);
	}
	return 0;
}
