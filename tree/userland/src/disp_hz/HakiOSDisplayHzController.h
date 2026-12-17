#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>

@interface PSSpecifier : NSObject
+ (instancetype)preferenceSpecifierNamed:(NSString *)name target:(id)target set:(SEL)set get:(SEL)get
    detail:(Class)detail cell:(NSInteger)cell edit:(Class)edit;
+ (instancetype)emptyGroupSpecifier;
- (void)setProperty:(id)value forKey:(NSString *)key;
- (id)propertyForKey:(NSString *)key;
@end

@interface PSViewController : UIViewController
@end

@interface PSListController : PSViewController {
@public
    NSArray *_specifiers;
}
- (NSArray *)loadSpecifiersFromPlistName:(NSString *)name target:(id)target;
- (NSArray *)specifiers;
@end

@interface HakiOSDisplayHzController : PSViewController
- (NSNumber *)readDisplayHz:(PSSpecifier *)specifier;
- (void)writeDisplayHz:(NSNumber *)value specifier:(PSSpecifier *)specifier;
@end
