#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <stdio.h>
#include <unistd.h>

@interface NSObject (HakiOSDiscovery)
- (instancetype)initWithBundleIdentifier:(NSString *)identifier error:(NSError **)error;
- (NSURL *)URL;
- (NSURL *)executableURL;
- (NSDictionary<NSString *, NSURL *> *)getGroupContainersCreatingIfNecessary:(BOOL)create;
+ (id)extensionWithIdentifier:(NSString *)identifier
  excludingDisabledExtensions:(BOOL)exclude error:(NSError **)error;
@end

static const char *display(NSString *str)
{
    return str.UTF8String ?: "-";
}

static void report(NSString *label, id object, NSError *error)
{
    printf("%s %s error=%s code=%ld\n", display(label), object ? "hit" : "miss",
        display(error.domain), (long)error.code);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2 || argc > 3) {
        fprintf(stderr, "usage: fp-discovery bundle-id [group-id]\n");
        return 2;
    }

    @autoreleasepool {
        NSString *identifier = [NSString stringWithUTF8String:argv[1]];
        if (!identifier.length) return 2;
        printf("uid=%u euid=%u id=%s\n", getuid(), geteuid(), argv[1]);
        alarm(12);
        void *lib = dlopen("/System/Library/Frameworks/CoreServices.framework/CoreServices", RTLD_LAZY);
        Class recordClass = NSClassFromString(@"LSApplicationExtensionRecord");
        Class extensionClass = NSClassFromString(@"NSExtension");
        if (!recordClass || !extensionClass) {
            fprintf(stderr, "missing classes: CoreServices=%s LS=%s NSExtension=%s\n",
                lib ? "loaded" : "unavailable", recordClass ? "yes" : "no",
                extensionClass ? "yes" : "no");
            return 3;
        }

        NSError *error = nil;
        puts("lookup LS");
        id record = [[recordClass alloc] initWithBundleIdentifier:identifier error:&error];
        report(@"LS", record, error);
        if (record) {
            printf("LS URL=%s executable=%s\n", display([record URL].path),
                display([record executableURL].path));
        }

        if (![extensionClass respondsToSelector:
                @selector(extensionWithIdentifier:excludingDisabledExtensions:error:)]) {
            fputs("NSExtension lookup selector unavailable\n", stderr);
            return 3;
        }

        puts("lookup NSExtension enabled");
        error = nil;
        id extension = [extensionClass extensionWithIdentifier:identifier
                                 excludingDisabledExtensions:YES error:&error];
        report(@"NSExtension enabled", extension, error);

        if (!extension) {
            puts("lookup NSExtension including disabled");
            error = nil;
            extension = [extensionClass extensionWithIdentifier:identifier
                                     excludingDisabledExtensions:NO error:&error];
            report(@"NSExtension including disabled", extension, error);
        }

        if (argc == 3 && record && [record respondsToSelector:
                @selector(getGroupContainersCreatingIfNecessary:)]) {
            puts("lookup LS groups with create=NO");
            NSString *groupID = [NSString stringWithUTF8String:argv[2]];
            NSDictionary<NSString *, NSURL *> *groups =
                [record getGroupContainersCreatingIfNecessary:NO];
            NSURL *url = groups[groupID];
            BOOL directory = NO;
            BOOL exists = url &&
                [[NSFileManager defaultManager] fileExistsAtPath:url.path isDirectory:&directory];
            printf("group=%s mapping=%s directory=%s\n", argv[2], url ? "hit" : "miss",
                exists && directory ? "visible" : "unseen");
        }
        alarm(0);
    }
    return 0;
}
