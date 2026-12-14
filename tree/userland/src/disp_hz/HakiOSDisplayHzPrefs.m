#import "HakiOSDisplayHzController.h"
#import <objc/runtime.h>
#include <sys/sysctl.h>

static IMP gOrigPrefsSpecifiers = NULL;

static NSArray *hakios_prefs_specifiers(id self, SEL _cmd) {
    NSArray *orig = ((NSArray *(*)(id, SEL))gOrigPrefsSpecifiers)(self, _cmd);
    if (!orig) return orig;

    for (PSSpecifier *sp in orig) {
        if ([[sp propertyForKey:@"id"] isEqualToString:@"HAKIOS_DISPLAY_HZ"]) {
            return orig;
        }
    }

    NSBundle *bundle = [NSBundle bundleWithPath:@"/var/jb/Library/PreferenceBundles/HakiOSDisplayHz.bundle"];
    Class ctrlClass = bundle ? [bundle principalClass] : Nil;
    if (!ctrlClass) {
        if (bundle && [bundle load]) {
            ctrlClass = [bundle principalClass];
        }
    }
    if (!ctrlClass) return orig;

    NSMutableArray *list = [orig mutableCopy];
    PSSpecifier *group = [PSSpecifier emptyGroupSpecifier];
    [group setProperty:@"HakiOS 显示设置（xaga CSOT 144 Hz）" forKey:@"label"];

    /* PSLinkCell == 2 */
    PSSpecifier *item = [PSSpecifier preferenceSpecifierNamed:@"刷新率 (60/90/120/144 Hz)"
                                                       target:self
                                                          set:NULL
                                                          get:NULL
                                                       detail:ctrlClass
                                                         cell:2
                                                         edit:Nil];
    [item setProperty:@"HAKIOS_DISPLAY_HZ" forKey:@"id"];
    [item setProperty:bundle.bundlePath forKey:@"bundle"];
    [item setProperty:@YES forKey:@"isController"];

    NSUInteger insertIdx = list.count > 1 ? 1 : list.count;
    [list insertObject:item atIndex:insertIdx];
    [list insertObject:group atIndex:insertIdx];
    Ivar iv = class_getInstanceVariable([self class], "_specifiers");
    if (iv) {
        object_setIvar(self, iv, list);
    }
    return list;
}

__attribute__((constructor))
static void hakios_display_hz_prefs_init(void) {
    Class cls = objc_getClass("PSUIPrefsListController");
    if (!cls) return;
    Method m = class_getInstanceMethod(cls, @selector(specifiers));
    if (!m) return;
    gOrigPrefsSpecifiers = method_setImplementation(m, (IMP)hakios_prefs_specifiers);
}
