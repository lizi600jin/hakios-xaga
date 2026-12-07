/* Explicit-URL CoreText gate: no registration and no changes to installed fonts. */
#include <CoreText/CoreText.h>
#include <CoreGraphics/CoreGraphics.h>
#include <stdio.h>
#include <string.h>
static void text(CFStringRef s, char out[256]) {
    if (!s || !CFStringGetCString(s, out, 256, kCFStringEncodingUTF8)) strcpy(out, "<null>");
}
int main(int argc, char **argv) {
    if (argc != 2) { fprintf(stderr, "usage: font_alias_check FONT.ttc\n"); return 2; }
    setvbuf(stdout, NULL, _IONBF, 0);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)argv[1], strlen(argv[1]), false);
    CFArrayRef list = url ? CTFontManagerCreateFontDescriptorsFromURL(url) : NULL;
    if (url) CFRelease(url);
    if (!list) { fprintf(stderr, "CoreText could not read TTC\n"); return 1; }
    CFMutableSetRef seen = CFSetCreateMutable(NULL, 0, &kCFTypeSetCallBacks);
    if (!seen) { CFRelease(list); return 1; }
    CFIndex count = CFArrayGetCount(list); unsigned good = 0, errors = count != 36;
    const UniChar chars[] = {0x4e2d, 0x6587, 0x6d4b, 0x8bd5};
    for (CFIndex i = 0; i < count; ++i) {
        CTFontDescriptorRef d = (CTFontDescriptorRef)CFArrayGetValueAtIndex(list, i);
        CFStringRef wanted = CTFontDescriptorCopyAttribute(d, kCTFontNameAttribute);
        CTFontRef font = CTFontCreateWithFontDescriptor(d, 17, NULL);
        CFStringRef actual = font ? CTFontCopyPostScriptName(font) : NULL;
        CGFontRef cg = font ? CTFontCopyGraphicsFont(font, NULL) : NULL;
        CFStringRef graphics = cg ? CGFontCopyPostScriptName(cg) : NULL;
        CGGlyph glyphs[4] = {0}; char w[256], a[256], g[256];
        text(wanted, w); text(actual, a); text(graphics, g);
        bool ok = wanted && actual && graphics && CFEqual(wanted, actual) &&
            strcmp(g, "LastResort") && strcmp(g, ".LastResort") &&
            !CFSetContainsValue(seen, wanted) && font && CTFontGetGlyphsForCharacters(font, chars, glyphs, 4);
        for (unsigned j = 0; j < 4; ++j) ok = ok && glyphs[j] != 0;
        if (wanted) CFSetAddValue(seen, wanted);
        printf("%s %s actual=%s CG=%s glyphs=%u,%u,%u,%u\n", ok ? "PASS" : "FAIL", w, a, g,
               glyphs[0], glyphs[1], glyphs[2], glyphs[3]);
        good += ok; errors += !ok;
        if (graphics) CFRelease(graphics);
        if (cg) CGFontRelease(cg);
        if (actual) CFRelease(actual);
        if (font) CFRelease(font);
        if (wanted) CFRelease(wanted);
    }
    const char *regions[] = {"SC", "TC", "HK"};
    const char *weights[] = {"Regular", "Semibold", "Medium", "Light", "Thin", "Ultralight"};
    for (unsigned hidden = 0; hidden < 2; ++hidden) for (unsigned r = 0; r < 3; ++r)
        for (unsigned w = 0; w < 6; ++w) {
            char expected[64]; snprintf(expected, sizeof(expected), "%sPingFang%s-%s", hidden ? "." : "", regions[r], weights[w]);
            CFStringRef name = CFStringCreateWithCString(NULL, expected, kCFStringEncodingUTF8);
            if (!name || !CFSetContainsValue(seen, name)) { fprintf(stderr, "MISSING %s\n", expected); ++errors; }
            if (name) CFRelease(name);
        }
    printf("CoreText: %u/%ld faces, 36 expected names, %u errors\n", good, (long)count, errors);
    CFRelease(seen); CFRelease(list); return errors ? 1 : 0;
}
