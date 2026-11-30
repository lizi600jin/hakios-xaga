/*
 * lsrebuild — ask LaunchServices to rebuild its database for one framework.
 *
 * Private SPI, 20F66, verified in the Objective-C metadata:
 *
 *   @interface LSApplicationWorkspace : NSObject
 *   + (instancetype)defaultWorkspace;
 *   - (void)rebuildDatabaseContentForFrameworkAtURL:(NSURL *)url
 *       completionHandler:(void (^)(BOOL success, NSError *error))completion;
 *
 * the method encoded "v32@0:8@16@?24". Both callback trampolines in that build
 * pass (error == nil, error).
 *
 * The server checks the XPC peer's entitlement
 * com.apple.lsapplicationworkspace.rebuildappdatabases and answers
 * NSOSStatusErrorDomain -54 when it is missing. An ad-hoc signature does not
 * carry it, and neither does a normal development one, so this is expected to
 * be refused here; the exit status says which happened.
 *
 * Only one request is submitted. The run loop is kept alive until the
 * completion comes back, with a 45-second ceiling: if it expires, the server
 * may already have started writing, so look at the store before retrying.
 */
#import <Foundation/Foundation.h>
#import <CoreServices/CoreServices.h>

@interface LSApplicationWorkspace : NSObject
+ (instancetype)defaultWorkspace;
- (void)rebuildDatabaseContentForFrameworkAtURL:(NSURL *)url
    completionHandler:(void (^)(BOOL success, NSError *error))completion;
@end

int
main(int argc, char **argv)
{
	@autoreleasepool {
		NSString *path = argc >= 2 ? [NSString stringWithUTF8String:argv[1]]
		    : @"/System/Library/Frameworks/FileProvider.framework";
		Class cls = NSClassFromString(@"LSApplicationWorkspace");

		setvbuf(stdout, NULL, _IONBF, 0);
		printf("lsrebuild: uid %d euid %d\n", getuid(), geteuid());
		if (cls == Nil) {
			printf("lsrebuild: LSApplicationWorkspace is not in this process\n");
			return 2;
		}
		id workspace = [cls defaultWorkspace];

		if (workspace == nil) {
			printf("lsrebuild: +defaultWorkspace returned nil\n");
			return 2;
		}
		NSURL *url = [NSURL fileURLWithPath:path isDirectory:YES];
		__block int done = 0;

		printf("lsrebuild: rebuilding %s\n", [path UTF8String]);
		[workspace rebuildDatabaseContentForFrameworkAtURL:url
		    completionHandler:^(BOOL success, NSError *error) {
			printf("lsrebuild: completion success=%d\n", success);
			if (error != nil) {
				printf("lsrebuild:   domain=%s code=%ld\n",
				    [[error domain] UTF8String], (long)[error code]);
				NSString *desc = [error localizedDescription];

				if (desc != nil) {
					printf("lsrebuild:   %s\n", [desc UTF8String]);
				}
				NSDictionary *ui = [error userInfo];

				if (ui != nil && [ui count] != 0) {
					printf("lsrebuild:   userInfo=%s\n",
					    [[ui description] UTF8String]);
				}
			}
			done = 1;
		}];

		/* the completion arrives on the main queue; pump it */
		NSDate *deadline = [NSDate dateWithTimeIntervalSinceNow:45.0];

		while (!done && [deadline timeIntervalSinceNow] > 0) {
			[[NSRunLoop mainRunLoop] runMode:NSDefaultRunLoopMode
			    beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.2]];
		}
		if (!done) {
			printf("lsrebuild: no completion in 45 s; the server may have started\n");
			return 3;
		}
	}
	return 0;
}
