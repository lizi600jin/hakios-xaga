/* HakiOS local installs: persona compatibility and ad-hoc signing metadata.
 * iOS 16.5 MICodeSigningVerifier calls libmis through a cache-optimized
 * direct branch. Hook its ObjC class method; preserve Apple's verifier and
 * its subsequent construction of a real MICodeSigningInfo instance.
 */
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "installd_adhoc.h"

typedef id (*verify_fn)(id, SEL, NSURL *, NSDictionary *, NSError **);
static verify_fn original_verify;

static BOOL
personas_are_supported(id self, SEL cmd)
{
	(void)self; (void)cmd;
	return NO;
}

static id
verify_local_adhoc(id self, SEL cmd, NSURL *url, NSDictionary *options, NSError **error)
{
	NSError *failure = nil;
	id info = original_verify(self, cmd, url, options, &failure);
	if (info != nil) return info;
	BOOL allow_adhoc = [options[@"AllowAdHocSigning"] boolValue];
	/* 20F66's class method puts this number in its own userInfo, before
	 * outer install layers wrap the NSError as NSUnderlyingError. */
	NSNumber *mis = failure.userInfo[@"LibMISErrorNumber"];
	BOOL has_mis = [mis isKindOfClass:[NSNumber class]];
	fprintf(stderr, "hakios: installd: verifier refused %s: AllowAdHocSigning=%d "
	    "LibMISErrorNumber=0x%08x present=%d: %s\n",
	    url.path.UTF8String, (int)allow_adhoc, has_mis ? mis.unsignedIntValue : 0,
	    (int)has_mis, failure.description.UTF8String);
	/* Only the known No code signature found error and an explicit ad-hoc
	 * request use the fallback; every other result is preserved. MIBundle
	 * sets allowAdhocSigning before this call when enforcement is disabled;
	 * do not widen this gate for ordinary, enforcement-enabled installs. */
	if (allow_adhoc && has_mis && mis.unsignedIntValue == 0xe800801cu) {
		info = adhoc_info(url);
		if (info != nil) {
			fprintf(stderr, "hakios: installd: local ad-hoc metadata for %s (SigningID=%s)\n",
			    url.path.UTF8String, [info[@"SigningID"] UTF8String]);
			if (error != NULL) *error = nil;
			return info;
		}
		fprintf(stderr, "hakios: installd: ad-hoc metadata refused; original error retained\n");
	}
	if (error != NULL) *error = failure;
	return nil;
}

static void
container_manager_fixes(void)
{
	Class cls = objc_getClass("MCMUserIdentityCache");
	Method method = cls ? class_getClassMethod(cls, sel_registerName("personasAreSupported")) : NULL;
	if (method == NULL) {
		fprintf(stderr, "hakios: installd: no +[MCMUserIdentityCache personasAreSupported]\n");
		return;
	}
	method_setImplementation(method, (IMP)personas_are_supported);
	fprintf(stderr, "hakios: installd: container manager: no personas\n");
}

__attribute__((constructor))
static void
hakios_installd_init(void)
{
	setvbuf(stderr, NULL, _IONBF, 0);
	fprintf(stderr, "hakios: installd: loaded in %s pid=%d\n", getprogname(), getpid());
	/* Load before lookup, including in the separately launched helper.
	 * Keep the framework resident while the saved implementation is used. */
	void *framework = dlopen("/System/Library/PrivateFrameworks/InstalledContentLibrary.framework/InstalledContentLibrary",
	    RTLD_NOW | RTLD_LOCAL);
	Class cls = framework ? objc_getClass("MICodeSigningVerifier") : Nil;
	SEL selector = sel_registerName("_validateSignatureAndCopyInfoForURL:withOptions:error:");
	Method method = cls ? class_getClassMethod(cls, selector) : NULL;
	/* Cache 20F66: @40@0:8@16@24^@32. Do not patch an unknown ABI. */
	const char *types = method ? method_getTypeEncoding(method) : NULL;
	if (types != NULL && strcmp(types, "@40@0:8@16@24^@32") == 0) {
		original_verify = (verify_fn)method_getImplementation(method);
		method_setImplementation(method, (IMP)verify_local_adhoc);
		fprintf(stderr, "hakios: installd: MICodeSigningVerifier metadata hook installed (%s)\n", types);
	} else {
		fprintf(stderr, "hakios: installd: verifier hook unavailable: framework=%p ABI=%s\n",
		    framework, types ? types : "missing");
	}
	container_manager_fixes();
}
