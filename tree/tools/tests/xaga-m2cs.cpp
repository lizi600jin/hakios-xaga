// Run the Metal decompressor's scalar code under host sanitizers.
// Usage: xaga-m2cs capture.raw out.m21s
#include <cstdint>
#include <cstdio>
#include <vector>
#include <algorithm>
using uint = unsigned int;
using uchar = unsigned char;
#define HK_DEVICE
#define HK_THREAD
#define HK_M2_CODE(...) __VA_ARGS__
#include "../../userland/src/hakios_m2cs.inc"
#undef HK_M2_CODE

int main(int argc, char **argv) {
    if (argc != 3) return 1;
    std::vector<uchar> src(3146048), dst(3133440);
    FILE *file = fopen(argv[1], "rb");
    if (!file || fread(src.data(), 1, src.size(), file) != src.size() ||
        fgetc(file) != EOF || ferror(file) || fclose(file)) return 2;
    uint errors = 0;
    for (uint i=0; i<dst.size()/64; ++i) errors += hk_expand(src.data(), dst.data(), i);
    printf("M2CS source=%zu target=%zu blocks=%zu errors=%u\n",
           src.size(), dst.size(), dst.size()/64, errors);
    if (errors) return 3;
    file = fopen(argv[2], "wb");
    if (!file || fwrite(dst.data(), 1, dst.size(), file)!=dst.size() || fclose(file)) return 4;

    // A 16-byte block with a long unary prefix cannot supply all its deltas.
    std::fill_n(src.data(), 16, 0xff);
    src[15]=0x1f;
    src[dst.size()]=0;
    if (hk_expand(src.data(),dst.data(),0)!=1) return 5;
    return 0;
}
