// Compile together with userland/src/hakios_m2cs_cpu.cpp.
#include "../../userland/src/hakios_m2cs_cpu.h"
#include <cstdio>
#include <vector>
#include <algorithm>

int main(int argc, char **argv) {
    if (argc != 3) return 1;
    std::vector<uint8_t> src(3146048), dst(3133440);
    FILE *file = fopen(argv[1], "rb");
    if (!file || fread(src.data(), 1, src.size(), file) != src.size() ||
        fgetc(file) != EOF || ferror(file) || fclose(file)) return 2;
    auto expand = [&](uint8_t *out, size_t length, size_t capacity, unsigned pitch) {
        return HKExpandM2CS(src.data(), length, pitch, 1088, out, capacity);
    };
    if (expand(src.data()+1,src.size(),dst.size(),1920)!=-1 ||
        expand(dst.data(),src.size()-1,dst.size(),1920)!=-1 ||
        expand(dst.data(),src.size(),dst.size()-1,1920)!=-1 ||
        expand(dst.data(),src.size(),dst.size(),1904)!=-1 ||
        expand(dst.data(),src.size(),dst.size(),1920)) return 3;
    file = fopen(argv[2], "wb");
    if (!file || fwrite(dst.data(), 1, dst.size(), file)!=dst.size() || fclose(file)) return 4;
    std::fill_n(src.data(),16,0xff);
    src[15]=0x1f;
    src[dst.size()]=0;
    return expand(dst.data(),src.size(),dst.size(),1920)==-2 ? 0 : 5;
}
