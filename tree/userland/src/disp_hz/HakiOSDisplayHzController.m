#import "HakiOSDisplayHzController.h"
#include <sys/sysctl.h>
#include <spawn.h>
#include <sys/wait.h>

extern char **environ;

@implementation HakiOSDisplayHzController

- (NSArray *)specifiers {
    if (!_specifiers) {
        _specifiers = [self loadSpecifiersFromPlistName:@"HakiOSDisplayHz" target:self];
    }
    return _specifiers;
}

- (NSNumber *)readDisplayHz:(PSSpecifier *)specifier {
    (void)specifier;
    uint32_t hz = 60;
    size_t len = sizeof(hz);
    if (sysctlbyname("kern.hakios.display_hz", &hz, &len, NULL, 0) != 0) {
        NSString *s = [NSString stringWithContentsOfFile:@"/private/var/hakios/display_hz"
                                                encoding:NSUTF8StringEncoding error:nil];
        if (s.integerValue >= 60) hz = (uint32_t)s.integerValue;
    }
    return @(hz);
}

- (void)writeDisplayHz:(NSNumber *)value specifier:(PSSpecifier *)specifier {
    (void)specifier;
    char hzBuf[16];
    snprintf(hzBuf, sizeof(hzBuf), "%u", value.unsignedIntValue);
    char *argv[] = {"/private/var/hakios/hakios_hz_helper", "set", hzBuf, NULL};
    pid_t pid = 0;
    if (posix_spawn(&pid, argv[0], NULL, NULL, argv, environ) == 0) {
        int st = 0;
        (void)waitpid(pid, &st, 0);
    }
}

@end
