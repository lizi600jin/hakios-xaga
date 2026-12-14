#include "hakios_m2cs_cpu.h"
#ifdef __APPLE__
#include <dispatch/dispatch.h>
#endif
using uint = unsigned int;
using uchar = unsigned char;
#define HK_DEVICE
#define HK_THREAD
#define HK_M2_CODE(...) __VA_ARGS__
#include "hakios_m2cs.inc"

int HKExpandM2CS(const uint8_t *src, size_t bytes, uint32_t pitch, uint32_t rows,
                 uint8_t *dst, size_t capacity) {
    constexpr size_t output = 1920u*1088u*3/2;
    if (!src || !dst || pitch!=1920 || rows!=1088 || bytes!=3146048 || capacity<output)
        return -1;
    uintptr_t s=reinterpret_cast<uintptr_t>(src), d=reinterpret_cast<uintptr_t>(dst);
    if (d>=s ? d-s<bytes : s-d<output) return -1;
    // Split on tile boundaries. Each worker writes a distinct byte range.
    constexpr uint batches=48, blocks=output/64/batches;
    static_assert(blocks*batches*64==output, "partial work unit");
    uint8_t errors[batches]={};
    auto expand = [&](size_t batch) {
        for (uint i=batch*blocks; i<(batch+1)*blocks; ++i) {
            if (hk_expand(src,dst,i)) { errors[batch]=1; break; }
        }
    };
#ifdef __APPLE__
    dispatch_apply_f(batches, DISPATCH_APPLY_AUTO, &expand, [](void *ctx, size_t i) {
        (*static_cast<decltype(expand)*>(ctx))(i);
    });
#else
    for (uint i=0; i<batches; ++i) expand(i);
#endif
    for (auto error : errors) if (error) return -2;
    return 0;
}
