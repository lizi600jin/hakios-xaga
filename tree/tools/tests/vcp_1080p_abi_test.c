/*
 * Host-side ABI / Annex-B validator self-test for the VCP 1080p H.264
 * dynamic SPS/PPS phase-1 changes.  Self-contained (no generated vector
 * headers) so it compiles and runs in well under a second:
 *
 *   cc -std=c11 -Wall -Wextra -Werror \
 *      -I tree/userland/src -I tree/mtk/mt6895/drivers/vdec \
 *      tree/tools/tests/vcp_1080p_abi_test.c -o /tmp/vcp_1080p_abi_test
 *
 * The synthetic 1080p-like AU below mirrors the real vdec_1080p_au0
 * structure: mixed 3/4-byte start codes, SPS(7)+PPS(8)+SEI(6)+IDR(5), and
 * emulation-prevention bytes (00 00 03) inside the SPS payload.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hakios.mt6895_vcp_ioctl.h"

static int g_fail, g_pass;

#define CHECK(cond) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

static void test_abi_layout(void) {
    CHECK(sizeof(struct hakios_vcp_stream_open) == 40u);
    CHECK(sizeof(struct hakios_vcp_stream_submit) == 56u);
    CHECK(sizeof(struct hakios_vcp_stream_close) == 32u);
    CHECK(sizeof(struct hakios_vcp_stream_read_frame) == 56u);
    CHECK(sizeof(struct hakios_vcp_stream_open_ext) == 56u);
    CHECK(sizeof(struct hakios_vcp_stream_open_v2) == 72u);
    CHECK(VCPIOC_STREAM_OPEN == 0xC0285601UL);
    CHECK(VCPIOC_STREAM_SUBMIT == 0xC0385602UL);
    CHECK(VCPIOC_STREAM_CLOSE == 0xC0205603UL);
    CHECK(VCPIOC_STREAM_READ_FRAME == 0xC0385604UL);
    CHECK(VCPIOC_STREAM_OPEN_EXT == 0xC0385605UL);
    CHECK(VCPIOC_STREAM_OPEN_V2 == 0xC0485606UL);
    CHECK(HK_VCP_STREAM_MAX_AU_BYTES == 65536u);
    CHECK(HAKIOS_VCP_STREAM_OPEN_V2_ABI == 1u);
    CHECK(HK_VCP_CODEC_H264 == 0u && HK_VCP_CODEC_HEVC == 1u);
    CHECK(sizeof(((struct hakios_vcp_stream_open_v2 *)0)->extradata_ptr) == 8u);
    CHECK(sizeof(((struct hakios_vcp_stream_open_v2 *)0)->raw_bytes) == 4u);
    CHECK(sizeof(((struct hakios_vcp_stream_open_ext *)0)->extradata_ptr) == 8u);
    CHECK(sizeof(((struct hakios_vcp_stream_submit *)0)->au_ptr) == 8u);
    CHECK(sizeof(((struct hakios_vcp_stream_read_frame *)0)->dst_ptr) == 8u);
}

static void test_h264_rules(void) {
    /* 1080p-like: 4B SPS(25B incl. EPB) + 4B PPS(5B) + 3B SEI(610B) + 3B IDR. */
    static uint8_t au1080[4 + 25 + 4 + 5 + 3 + 610 + 3 + 39811];
    size_t o = 0;
    memcpy(au1080 + o, "\x00\x00\x00\x01\x67\x4d\x40\x28\xdb\x01\xe0\x08", 12); o += 12;
    memcpy(au1080 + o, "\x9f\x97\x01\x10\x00\x00\x03\x00\x10\x00\x00\x03\x03", 13); o += 13;
    memcpy(au1080 + o, "\x00\x00\x00\x01\x68\xea\xc3\xcb\x20", 9); o += 9;
    memcpy(au1080 + o, "\x00\x00\x01\x06\x05\xff", 6); o += 6;
    memset(au1080 + o, 0x55, 604); o += 604;
    memcpy(au1080 + o, "\x00\x00\x01\x65\x88\x84\x21", 7); o += 7;
    memset(au1080 + o, 0xaa, 39814); o += 39814;
    CHECK(o == sizeof(au1080));
    CHECK(sizeof(au1080) == 40465u);

    static const uint8_t ok3[] = {
        0,0,1, 0x67,0xaa,0xbb,0xcc,
        0,0,1, 0x68,0xdd,0xee,0xff,
        0,0,1, 0x65,0x88,0x99,0xaa,0xbb,
    };
    static const uint8_t ok_trail[] = {
        0,0,0,1, 0x67,0xaa,0xbb,0xcc,
        0,0,0,1, 0x68,0xdd,0xee,
        0,0,0,1, 0x65,0x88,0x99,
        0,0,0,1, 0x41,0x11,0x22,
        0,0,0,1, 0x06,0x05,0x01,
    };
    static const uint8_t ok_epb[] = {
        0,0,0,1, 0x67,0xaa,0x00,0x00,0x03,0x01,0xbb,
        0,0,0,1, 0x68,0xdd,0xee,
        0,0,0,1, 0x65,0x88,0x99,
    };
    static const uint8_t bad_order[] = {
        0,0,0,1, 0x68,0xdd,0xee,
        0,0,0,1, 0x67,0xaa,0xbb,0xcc,
        0,0,0,1, 0x65,0x88,0x99,
    };
    static const uint8_t bad_noidr[] = {
        0,0,0,1, 0x67,0xaa,0xbb,0xcc,
        0,0,0,1, 0x68,0xdd,0xee,0xff,
        0,0,0,1, 0x06,0x05,0x01,0x02,
    };
    static const uint8_t bad_sps_after[] = {
        0,0,0,1, 0x67,0xaa,0xbb,0xcc,
        0,0,0,1, 0x68,0xdd,0xee,
        0,0,0,1, 0x65,0x88,0x99,
        0,0,0,1, 0x67,0xaa,0xbb,0xcc,
    };
    static const uint8_t bad_pps_after[] = {
        0,0,0,1, 0x67,0xaa,0xbb,0xcc,
        0,0,0,1, 0x68,0xdd,0xee,
        0,0,0,1, 0x65,0x88,0x99,
        0,0,1, 0x68,0xdd,0xee,
    };
    static const uint8_t bad_forbidden[] = {
        0,0,0,1, 0xe7,0xaa,0xbb,0xcc,
        0,0,0,1, 0x68,0xdd,0xee,
        0,0,0,1, 0x65,0x88,0x99,
    };
    static const uint8_t bad_trail[] = {
        0,0,0,1, 0x67,0xaa,0xbb,0xcc,
        0,0,0,1, 0x68,0xdd,0xee,
        0,0,0,1, 0x65,0x88,0x99,
        0,0,0,1,
    };
    static const uint8_t bad_slice_first[] = {
        0,0,0,1, 0x41,0x88,0x84,0x21,
        0,0,0,1, 0x41,0x9a,0x00,0x11,
    };
    static const uint8_t bad_truncated[] = {
        0,0,0,1, 0x67,0xaa,0xbb,0xcc,
        0,0,1, 0x68,
    };
    CHECK(hk_vcp_stream_ext_validate_h264(au1080, (uint32_t)sizeof(au1080)) == 1);
    CHECK(hk_vcp_stream_ext_validate_h264(ok3, sizeof(ok3)) == 1);
    CHECK(hk_vcp_stream_ext_validate_h264(ok_trail, sizeof(ok_trail)) == 1);
    CHECK(hk_vcp_stream_ext_validate_h264(ok_epb, sizeof(ok_epb)) == 1);
    CHECK(hk_vcp_stream_ext_validate_h264(bad_order, sizeof(bad_order)) == 0);
    CHECK(hk_vcp_stream_ext_validate_h264(bad_noidr, sizeof(bad_noidr)) == 0);
    CHECK(hk_vcp_stream_ext_validate_h264(bad_sps_after, sizeof(bad_sps_after)) == 0);
    CHECK(hk_vcp_stream_ext_validate_h264(bad_pps_after, sizeof(bad_pps_after)) == 0);
    CHECK(hk_vcp_stream_ext_validate_h264(bad_forbidden, sizeof(bad_forbidden)) == 0);
    CHECK(hk_vcp_stream_ext_validate_h264(bad_trail, sizeof(bad_trail)) == 0);
    CHECK(hk_vcp_stream_ext_validate_h264(bad_slice_first, sizeof(bad_slice_first)) == 0);
    CHECK(hk_vcp_stream_ext_validate_h264(bad_truncated, sizeof(bad_truncated)) == 0);
    CHECK(hk_vcp_stream_ext_validate_h264(NULL, 64u) == 0);
    CHECK(hk_vcp_stream_ext_validate_h264(ok3, 4u) == 0);
    static uint8_t too_big[65537];
    memset(too_big, 0, sizeof(too_big));
    CHECK(hk_vcp_stream_ext_validate_h264(too_big, 65537u) == 0);

    /* Walk the 1080p-like AU: NAL order must be 7, 8, 6, 5 and start codes
     * must be 4, 4, 3, 3 bytes (matching the real 1080p AU0 layout). */
    static const uint8_t types1080[4] = { 7u, 8u, 6u, 5u };
    static const uint32_t sc1080[4] = { 4u, 4u, 3u, 3u };
    uint32_t off = 0u, found = 0u;
    while (off < sizeof(au1080)) {
        uint32_t sc;
        if (off + 4u <= sizeof(au1080) && au1080[off] == 0 && au1080[off+1] == 0 &&
            au1080[off+2] == 0 && au1080[off+3] == 1) sc = 4u;
        else if (off + 3u <= sizeof(au1080) && au1080[off] == 0 && au1080[off+1] == 0 &&
                 au1080[off+2] == 1) sc = 3u;
        else break;
        if (found < 4u) {
            CHECK((au1080[off+sc] & 0x1fu) == types1080[found]);
            CHECK(sc == sc1080[found]);
        }
        found++;
        hk_vcp_annexb_skip_nal(au1080, (uint32_t)sizeof(au1080), &off, sc);
    }
    CHECK(found == 4u);
}

static void test_hevc_rules(void) {
    /* VPS(32)+SPS(33)+PPS(34)+SEI_PREFIX(39)x2+IRAP(20). */
    static const uint8_t ok[] = {
        0,0,0,1, 0x40,0x01,0x0c,0x01,
        0,0,0,1, 0x42,0x01,0x01,0x01,
        0,0,0,1, 0x44,0x01,0xc1,0x73,
        0,0,0,1, 0x4e,0x01,0x50,0x01,
        0,0,0,1, 0x4e,0x01,0x50,0x02,
        0,0,0,1, 0x28,0x01,0xaf,0x10,
    };
    /* 3-byte start codes and AUD(35) between PPS and IRAP. */
    static const uint8_t ok_aud3[] = {
        0,0,1, 0x40,0x01,0x0c,0x01,
        0,0,1, 0x42,0x01,0x01,0x01,
        0,0,1, 0x44,0x01,0xc1,0x73,
        0,0,1, 0x46,0x01,0x50,
        0,0,1, 0x26,0x01,0xaf,0x10,
    };
    static const uint8_t bad_novps[] = {
        0,0,0,1, 0x42,0x01,0x01,0x01,
        0,0,0,1, 0x44,0x01,0xc1,0x73,
        0,0,0,1, 0x26,0x01,0xaf,0x10,
    };
    static const uint8_t bad_vcl_before_irap[] = {
        0,0,0,1, 0x40,0x01,0x0c,0x01,
        0,0,0,1, 0x42,0x01,0x01,0x01,
        0,0,0,1, 0x44,0x01,0xc1,0x73,
        0,0,0,1, 0x02,0x01,0xaf,0x10,
        0,0,0,1, 0x26,0x01,0xaf,0x10,
    };
    static const uint8_t bad_vps_after[] = {
        0,0,0,1, 0x40,0x01,0x0c,0x01,
        0,0,0,1, 0x42,0x01,0x01,0x01,
        0,0,0,1, 0x44,0x01,0xc1,0x73,
        0,0,0,1, 0x26,0x01,0xaf,0x10,
        0,0,0,1, 0x40,0x01,0x0c,0x01,
    };
    static const uint8_t bad_forbidden[] = {
        0,0,0,1, 0xc0,0x01,0x0c,0x01,
        0,0,0,1, 0x42,0x01,0x01,0x01,
        0,0,0,1, 0x44,0x01,0xc1,0x73,
        0,0,0,1, 0x26,0x01,0xaf,0x10,
    };
    CHECK(hk_vcp_stream_ext_validate_hevc(ok, sizeof(ok)) == 1);
    CHECK(hk_vcp_stream_ext_validate_hevc(ok_aud3, sizeof(ok_aud3)) == 1);
    CHECK(hk_vcp_stream_ext_validate_hevc(bad_novps, sizeof(bad_novps)) == 0);
    CHECK(hk_vcp_stream_ext_validate_hevc(bad_vcl_before_irap, sizeof(bad_vcl_before_irap)) == 0);
    CHECK(hk_vcp_stream_ext_validate_hevc(bad_vps_after, sizeof(bad_vps_after)) == 0);
    CHECK(hk_vcp_stream_ext_validate_hevc(bad_forbidden, sizeof(bad_forbidden)) == 0);
    static const uint8_t not_hevc[] = {
        0,0,0,1, 0x67,0xaa,0xbb,0xcc,
        0,0,0,1, 0x68,0xdd,0xee,
        0,0,0,1, 0x65,0x88,0x99,
    };
    CHECK(hk_vcp_stream_ext_validate_hevc(not_hevc, sizeof(not_hevc)) == 0);
}

static void test_au_param_scan(void) {
    static const uint8_t vcl_only[] = {
        0,0,0,1, 0x65,0x88,0x84,0x1d,
        0,0,0,1, 0x41,0x9a,0x00,0x11,
    };
    static const uint8_t with_sps[] = {
        0,0,0,1, 0x67,0x42,0xc0,0x1f,
        0,0,0,1, 0x65,0x88,0x84,0x1d,
    };
    static const uint8_t with_pps3[] = {
        0,0,1, 0x68,0xce,0x09,0x2c,
        0,0,1, 0x65,0x88,0x84,0x1d,
    };
    static const uint8_t non_annexb[] = { 0x00,0x00,0x00,0x67,0x42,0x65,0x88,0x11 };
    CHECK(hk_vcp_au_has_param_set(HK_VCP_CODEC_H264, vcl_only, sizeof(vcl_only)) == 0);
    CHECK(hk_vcp_au_has_param_set(HK_VCP_CODEC_H264, with_sps, sizeof(with_sps)) == 1);
    CHECK(hk_vcp_au_has_param_set(HK_VCP_CODEC_H264, with_pps3, sizeof(with_pps3)) == 1);
    CHECK(hk_vcp_au_has_param_set(HK_VCP_CODEC_H264, non_annexb, sizeof(non_annexb)) == 0);
    static const uint8_t hevc_vcl_only[] = {
        0,0,0,1, 0x02,0x01,0xaf,0x10,
        0,0,0,1, 0x00,0x01,0x9a,0x11,
    };
    CHECK(hk_vcp_au_has_param_set(HK_VCP_CODEC_HEVC, hevc_vcl_only, sizeof(hevc_vcl_only)) == 0);
    static const uint8_t hevc_vps[] = {
        0,0,0,1, 0x40,0x01,0x0c,0x01,
        0,0,0,1, 0x26,0x01,0xaf,0x10,
    };
    static const uint8_t hevc_pps[] = {
        0,0,0,1, 0x44,0x01,0xc1,0x73,
        0,0,0,1, 0x26,0x01,0xaf,0x10,
    };
    CHECK(hk_vcp_au_has_param_set(HK_VCP_CODEC_HEVC, hevc_vps, sizeof(hevc_vps)) == 1);
    CHECK(hk_vcp_au_has_param_set(HK_VCP_CODEC_HEVC, hevc_pps, sizeof(hevc_pps)) == 1);
}

int main(void) {
    test_abi_layout();
    test_h264_rules();
    test_hevc_rules();
    test_au_param_scan();
    if (g_fail) {
        fprintf(stderr, "FAIL: vcp_1080p_abi_test (%d passed, %d failed)\n", g_pass, g_fail);
        return 1;
    }
    printf("PASS: vcp_1080p_abi_test (%d checks)\n", g_pass);
    return 0;
}