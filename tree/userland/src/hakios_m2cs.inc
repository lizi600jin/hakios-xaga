// Xaga M2CS with 1920x1088 storage. Codeword and predictor reference:
// chromium/src media/gpu/v4l2/mt21/mt21_util.h at f10588a2. Single-plane
// offsets below were measured on xaga. Also compiled by xaga-m2cs.cpp.
HK_M2_CODE(
static uint hk_take(HK_DEVICE const uchar *raw, HK_THREAD uint &pos, uint end, uint bits) {
    uint cursor = pos;
    if (cursor + bits > end) {
        pos = end + 1u;
        return 0u;
    }
    pos = cursor + bits;
    // MSB first, bytes reversed within each 16-byte line.
    uint b = cursor >> 3;
    uint pair = uint(raw[b ^ 15u]) << 8;
    uint offset = cursor & 7u;
    if (offset + bits > 8u) pair |= raw[(b + 1u) ^ 15u];
    return (pair >> (16u - offset - bits)) & ((1u << bits) - 1u);
}
static int hk_delta(HK_DEVICE const uchar *raw, HK_THREAD uint &pos, uint end, uint k) {
    uint q = 0u;
    while (q < k + 7u && hk_take(raw, pos, end, 1u)) ++q;
    if (!q) {
        int m = int(hk_take(raw, pos, end, k-1u));
        return m && hk_take(raw, pos, end, 1u) ? -m : m;
    }
    uint rest = q == k + 7u ? (k >= 4u ? 7u : 8u) : k;
    uint n = (q << k) + hk_take(raw, pos, end, rest);
    int magnitude = int(n >> 1);
    return n & 1u ? -magnitude : magnitude;
}
static uint hk_component(HK_DEVICE const uchar *raw, HK_DEVICE uchar *dst,
                         uint pos, uint end, uint base, uint step) {
    uint k = 1u + hk_take(raw, pos, end, 3u);
    int seed = int(hk_take(raw, pos, end, 8u));
    // Previous row in a byte shift register. The newest byte is always
    // at the low end of a. Luma has 16 samples per row, U and V each 8.
    uint a = 0u, b = 0u, c = 0u, d = 0u;
    uint width = 16u/step;
    for (uint row = 0u; row < 4u; ++row) {
        int upperRight = 0, right = 0;
        for (uint j = 0u; j < width; ++j) {
            uint prev = step == 1u ? d : b;
            int up = int(prev >> 24);
            int value = seed;
            if (k != 8u && (row || j)) {
                int pred = row ? up : right;
                if (row && j) {
                    int low = up < right ? up : right;
                    int high = up + right - low;
                    int corner = upperRight;
                    if (j+1u < width && (corner < low || corner > high))
                        corner = int((prev >> 16) & 255u);
                    pred = corner < low ? low : (corner > high ? high : up+right-corner);
                }
                value = (pred + hk_delta(raw, pos, end, k)) & 255;
            }
            dst[base + row*16u + (width-1u-j)*step] = uchar(value);
            upperRight = up;
            right = value;
            d = (d << 8) | (c >> 24);
            c = (c << 8) | (b >> 24);
            b = (b << 8) | (a >> 24);
            a = (a << 8) | uint(value);
        }
    }
    return pos;
}
static uint hk_expand(HK_DEVICE const uchar *raw, HK_DEVICE uchar *dst, uint idx) {
    // Each 128-byte region contains two independent 64-byte output blocks.
    // The second payload starts immediately after the first payload.
    bool chroma = idx >= 32640u;
    uint table = chroma ? 3141760u : 3133440u;
    uint n = chroma ? idx-32640u : idx;
    uint code = uint(raw[table + n/4u]) >> ((n & 2u)*2u);
    uint first = 16u + 16u*(code & 3u);
    uint len = idx & 1u ? 16u + 16u*((code >> 2u) & 3u) : first;
    uint src = (idx/2u)*128u + (idx & 1u ? first : 0u);
    uint base = idx*64u;
    if (len == 64u) {
        for (uint i = 0u; i < 64u; ++i) dst[base+i] = raw[src+i];
        return 0u;
    }
    uint bit = src*8u, end = bit+len*8u;
    if (chroma) bit = hk_component(raw, dst, bit, end, base+1u, 2u);
    bit = hk_component(raw, dst, bit, end, base, chroma ? 2u : 1u);
    return bit > end ? 1u : 0u;
}
)
