#ifndef HAKIOS_MT6895_VCP_IOCTL_H
#define HAKIOS_MT6895_VCP_IOCTL_H

#include <stdint.h>

/*
 * Shared ABI for /dev/hakios-vcp generic STREAM seam.
 *
 * The legacy text command interface remains for diagnostics/fixtures.
 * This typed ABI is the only path that crosses into the persistent
 * codec session with caller-provided AU bytes; it never accepts physical
 * addresses and never exposes reboot/diagnostic commands.
 *
 * ioctl numbers are fixed (not libc-derived) so 64-bit Darwin userland
 * and host-side Linux tests encode identical values.
 */
#define HAKIOS_VCP_STREAM_ABI_VERSION   1u
#define HK_VCP_CODEC_H264               0u
#define HK_VCP_CODEC_HEVC               1u
#define HK_VCP_STREAM_MAX_AU_BYTES      65536u

#define HK_VCP_STREAM_STATE_CLOSED      0u
#define HK_VCP_STREAM_STATE_READY       1u
#define HK_VCP_STREAM_STATE_ERROR       2u

/* dir=3 (IOC_INOUT), magic='V'(0x56), size encoded in bits 16..29. */
#define VCPIOC_STREAM_OPEN              0xC0285601UL   /* 40 bytes */
#define VCPIOC_STREAM_SUBMIT            0xC0385602UL   /* 56 bytes */
#define VCPIOC_STREAM_CLOSE             0xC0205603UL   /* 32 bytes */
#define VCPIOC_STREAM_READ_FRAME        0xC0385604UL   /* 56 bytes */
/* ABI extension: caller supplies Annex-B SPS+PPS+IDR extradata instead of the
 * built-in 720p baseline fixture, enabling arbitrary H.264 720p streams. */
#define VCPIOC_STREAM_OPEN_EXT          0xC0385605UL   /* 56 bytes */

struct hakios_vcp_stream_open {
    uint32_t abi_version;
    uint32_t codec;        /* HK_VCP_CODEC_* */
    uint32_t width;
    uint32_t height;
    uint32_t bitdepth;     /* 8 today; 10 reserved for later HDR path */
    uint32_t flags;        /* must be 0 */
    uint32_t session_id;   /* out: 1 on success, 0 on failure */
    uint32_t state;        /* out: HK_VCP_STREAM_STATE_* */
    int32_t  status;       /* out: 0 or negative VCP_ERR_* */
    uint32_t reserved;     /* must be 0 */
};

struct hakios_vcp_stream_submit {
    uint32_t abi_version;
    uint32_t session_id;   /* must match the open session */
    uint32_t au_len;
    uint32_t flags;        /* must be 0 */
    uint64_t au_ptr;       /* user virtual address of AU bytes */
    uint64_t pts;          /* caller timestamp, carried for future ABI use */
    int32_t  result;       /* out: 0 or negative VCP_ERR_* */
    uint32_t fb_display;   /* out: decoder display-buffer counter */
    uint32_t stage;        /* out: decoder engine stage */
    uint32_t error_map;    /* out: decoder error map */
    uint32_t unexpected_msg;
    uint32_t out_flags;    /* bit0 dma_pending, bit1 engine_held, bit2 vde0, bit3 vde1 */
};

struct hakios_vcp_stream_close {
    uint32_t abi_version;
    uint32_t session_id;
    uint32_t flags;        /* must be 0 */
    int32_t  deinit_rc;    /* out: VCP_OK or negative VCP_ERR_* */
    int32_t  stop_rc;      /* out: VCP_OK or negative VCP_ERR_* */
    int32_t  status;       /* out: overall 0 or negative VCP_ERR_* */
    uint32_t state;        /* out: HK_VCP_STREAM_STATE_* */
    uint32_t was_open;     /* out: 1 if a persistent session was open */
};

struct hakios_vcp_stream_read_frame {
    uint32_t abi_version;
    uint32_t session_id;
    uint32_t flags;        /* must be 0 */
    uint32_t dst_len;      /* in: user buffer capacity */
    uint64_t dst_ptr;      /* in: user virtual address for raw frame */
    uint32_t bytes;        /* out: bytes copied */
    uint32_t fb_index;     /* out: decoder FB slot 0..9 */
    uint32_t fb_display;   /* out: display counter after last submit */
    uint32_t fourcc;       /* out: decoder VSI fourcc */
    uint32_t pic_w;        /* out: coded picture width */
    uint32_t pic_h;        /* out: coded picture height */
    uint32_t buf_w;        /* out: decoder buffer width */
    uint32_t buf_h;        /* out: decoder buffer height */
};

struct hakios_vcp_stream_open_ext {
    uint32_t abi_version;
    uint32_t codec;        /* HK_VCP_CODEC_H264 */
    uint32_t width;        /* 1280 today */
    uint32_t height;       /* 720 today */
    uint32_t bitdepth;     /* 8 */
    uint32_t flags;        /* must be 0 */
    uint64_t extradata_ptr;/* user VA: Annex-B SPS(7)+PPS(8)+IDR(5)... */
    uint32_t extradata_len;/* 12..HK_VCP_STREAM_MAX_AU_BYTES */
    uint32_t session_id;   /* out: 1 on success */
    uint32_t state;        /* out: HK_VCP_STREAM_STATE_* */
    int32_t  status;       /* out: 0 or negative VCP_ERR_* */
    uint32_t reserved;     /* must be 0 */
};

#define HK_VCP_STREAM_OUT_DMA_PENDING   (1u << 0)
#define HK_VCP_STREAM_OUT_ENGINE_HELD   (1u << 1)
#define HK_VCP_STREAM_OUT_VDE0_ON       (1u << 2)
#define HK_VCP_STREAM_OUT_VDE1_ON       (1u << 3)

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(struct hakios_vcp_stream_open) == 40u, "open ABI size mismatch");
_Static_assert(sizeof(struct hakios_vcp_stream_submit) == 56u, "submit ABI size mismatch");
_Static_assert(sizeof(struct hakios_vcp_stream_close) == 32u, "close ABI size mismatch");
_Static_assert(sizeof(struct hakios_vcp_stream_read_frame) == 56u, "read_frame ABI size mismatch");
_Static_assert(sizeof(struct hakios_vcp_stream_open_ext) == 56u, "open_ext ABI size mismatch");
#endif

#endif /* HAKIOS_MT6895_VCP_IOCTL_H */