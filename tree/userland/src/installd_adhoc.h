/* Local ad-hoc metadata fallback for MICodeSigningVerifier. This is not a
 * certificate/trust verifier: the HakiOS kernel accepts local ad-hoc code.
 * Refuse unsupported formats, encrypted code and mismatching code-page hashes. */
#include <CommonCrypto/CommonDigest.h>
#include <mach-o/loader.h>

static uint32_t
adhoc_be32(const unsigned char *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static BOOL
adhoc_hash(const void *bytes, size_t size, unsigned type, unsigned char *out)
{
	if (size > UINT32_MAX) return NO;
	if (type == 1) { CC_SHA1(bytes, (CC_LONG)size, out); return YES; }
	if (type == 2 || type == 3) { CC_SHA256(bytes, (CC_LONG)size, out); return YES; }
	return NO;
}

static NSString *
adhoc_string(const unsigned char *cd, size_t size, uint32_t offset)
{
	if (offset >= size) return nil;
	const unsigned char *end = memchr(cd + offset, 0, size - offset);
	if (end == NULL || end == cd + offset) return nil;
	return [[[NSString alloc] initWithBytes:cd + offset length:(NSUInteger)(end - cd - offset)
	    encoding:NSUTF8StringEncoding] autorelease];
}

static NSDictionary *
adhoc_info(NSURL *url)
{
	NSURL *executable = url;
	NSNumber *directory = nil;
	[url getResourceValue:&directory forKey:NSURLIsDirectoryKey error:NULL];
	NSBundle *bundle = directory.boolValue ? [NSBundle bundleWithURL:url] : nil;
	if (bundle != nil) executable = bundle.executableURL;
	else if (directory.boolValue) return nil;
	if (executable == nil || !executable.isFileURL) return nil;
	NSData *file = [NSData dataWithContentsOfURL:executable options:NSDataReadingMappedIfSafe error:NULL];
	const unsigned char *bytes = file.bytes;
	size_t length = file.length;
	if (length < sizeof(struct mach_header_64)) return nil;
	struct mach_header_64 header;
	memcpy(&header, bytes, sizeof header);
	/* Fat containers and CodeDirectory64 limits are deliberately unsupported. */
	if (header.magic != MH_MAGIC_64 || header.sizeofcmds > length - sizeof header) return nil;
	size_t at = sizeof header, end = at + header.sizeofcmds;
	uint32_t signature = 0, signature_size = 0;
	for (uint32_t i = 0; i < header.ncmds; i++) {
		struct load_command command;
		if (end - at < sizeof command) return nil;
		memcpy(&command, bytes + at, sizeof command);
		if (command.cmdsize < sizeof command || command.cmdsize > end - at) return nil;
		if (command.cmd == LC_ENCRYPTION_INFO || command.cmd == LC_ENCRYPTION_INFO_64) {
			/* Both layouts have cryptid at +16. */
			uint32_t cryptid;
			if (command.cmdsize < 20) return nil;
			memcpy(&cryptid, bytes + at + 16, sizeof cryptid);
			if (cryptid != 0) return nil;
		}
		if (command.cmd == LC_CODE_SIGNATURE) {
			struct linkedit_data_command sig;
			if (command.cmdsize < sizeof sig) return nil;
			memcpy(&sig, bytes + at, sizeof sig);
			signature = sig.dataoff; signature_size = sig.datasize;
		}
		at += command.cmdsize;
	}
	if (signature > length || signature_size > length - signature || signature_size < 12) return nil;
	const unsigned char *super = bytes + signature;
	uint32_t size = adhoc_be32(super + 4), count = adhoc_be32(super + 8);
	if (adhoc_be32(super) != 0xfade0cc0 || size < 12 || size > signature_size || count > (size - 12) / 8) return nil;
	const unsigned char *cd = NULL, *ent = NULL;
	uint32_t cd_size = 0, ent_size = 0;
	for (uint32_t i = 0; i < count; i++) {
		uint32_t slot = adhoc_be32(super + 12 + i * 8), offset = adhoc_be32(super + 16 + i * 8);
		if (offset > size || size - offset < 8) return nil;
		uint32_t blob_size = adhoc_be32(super + offset + 4);
		if (blob_size < 8 || blob_size > size - offset) return nil;
		/* ldid's local files may have CodeDirectory flags=0 despite having
		 * no CMS. Do not mistake that for an Apple/certificate signature. */
		if (slot == 0x1000) return nil;
		if (slot == 0) { cd = super + offset; cd_size = blob_size; }
		if (slot == 5) { ent = super + offset; ent_size = blob_size; }
	}
	if (cd == NULL || cd_size < 44 || adhoc_be32(cd) != 0xfade0c02) return nil;
	uint32_t version = adhoc_be32(cd + 8), flags = adhoc_be32(cd + 12);
	uint32_t hashes = adhoc_be32(cd + 16), identifier = adhoc_be32(cd + 20);
	uint32_t special = adhoc_be32(cd + 24), slots = adhoc_be32(cd + 28), limit = adhoc_be32(cd + 32);
	unsigned hash_size = cd[36], hash_type = cd[37], page_bits = cd[39];
	if ((flags != 0 && flags != 2 && flags != 0x20002) ||
	    limit == 0 || limit > signature || page_bits == 0 || page_bits > 20) return nil;
	if (version >= 0x20100 && (cd_size < 48 || adhoc_be32(cd + 44) != 0)) return nil;
	if (version >= 0x20300 && (cd_size < 64 || adhoc_be32(cd + 56) || adhoc_be32(cd + 60))) return nil;
	if (!((hash_type == 1 && hash_size == 20) || (hash_type == 2 && hash_size == 32) ||
	    (hash_type == 3 && hash_size == 20))) return nil;
	if (hashes > cd_size || slots > (cd_size - hashes) / hash_size || special > hashes / hash_size) return nil;
	uint32_t page = 1u << page_bits;
	if (slots != ((uint64_t)limit + page - 1) / page) return nil;
	unsigned char digest[CC_SHA256_DIGEST_LENGTH];
	for (uint32_t i = 0; i < slots; i++) {
		size_t start = (size_t)i * page, span = limit - start;
		if (span > page) span = page;
		if (!adhoc_hash(bytes + start, span, hash_type, digest) ||
		    memcmp(digest, cd + hashes + (size_t)i * hash_size, hash_size)) return nil;
	}
	NSDictionary *entitlements = @{};
	if (ent != NULL) {
		if (special < 5 || adhoc_be32(ent) != 0xfade7171 ||
		    !adhoc_hash(ent, ent_size, hash_type, digest) ||
		    memcmp(digest, cd + hashes - 5 * hash_size, hash_size)) return nil;
		id plist = [NSPropertyListSerialization propertyListWithData:
		    [NSData dataWithBytes:ent + 8 length:ent_size - 8] options:0 format:NULL error:NULL];
		if (![plist isKindOfClass:[NSDictionary class]]) return nil;
		entitlements = plist;
	}
	NSString *name = adhoc_string(cd, cd_size, identifier);
	if (name == nil || !adhoc_hash(cd, cd_size, hash_type, digest)) return nil;
	/* MIBundle subsequently checks equality and reports error 77. Keep
	 * the signed identifier; a test bundle must be signed with its own ID. */
	if (bundle.bundleIdentifier != nil && ![name isEqualToString:bundle.bundleIdentifier])
		fprintf(stderr, "hakios: installd: SigningID=%s differs from CFBundleIdentifier=%s; "
		    "MIBundle will reject this package\n", name.UTF8String, bundle.bundleIdentifier.UTF8String);
	/* 20F66 requires SignerType to be an NSNumber object; @0 is non-nil
	 * and switch case 0 succeeds. SigningID/SignatureVersion/Entitlements
	 * are read as NSString/NSNumber/NSDictionary. No certificate is invented:
	 * the caller's allowAdhocSigning permits the certificate-less path. */
	NSMutableDictionary *info = [NSMutableDictionary dictionaryWithDictionary:@{
	    @"SigningID": name, @"CdHash": [NSData dataWithBytes:digest length:20],
	    @"SignatureVersion": @(version), @"Entitlements": entitlements,
	    @"SignerType": @0, @"ValidatedByProfile": @NO,
	    @"ValidatedByUniversalProfile": @NO, @"ValidatedByLocalProfile": @NO,
	    @"IsNativeForPlatform": @NO }];
	if (version >= 0x20200 && cd_size >= 52) {
		uint32_t offset = adhoc_be32(cd + 48);
		NSString *team = offset ? adhoc_string(cd, cd_size, offset) : nil;
		if (team != nil) info[@"TeamID"] = team;
	}
	return info;
}
