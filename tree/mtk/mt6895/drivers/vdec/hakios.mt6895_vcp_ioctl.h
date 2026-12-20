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
#define HAKIOS_VCP_STREAM_OPEN_V2_ABI   1u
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
 * built-in 720p baseline fixture, enabling arbitrary H.264 streams.  Accepts
 * 1280x720 (stream-open-720) and 1920x1080 (stream-open-1080) 8-bit H.264. */
#define VCPIOC_STREAM_OPEN_EXT          0xC0385605UL   /* 56 bytes */
/* ABI extension v2: 1920x1080 8-bit H.264 or 1280x720 10-bit HEVC Main10
 * dynamic open that also returns exact decoder output metadata
 * (fourcc/pic/buf/raw_bytes) collected from the first-IDR VSI. */
#define VCPIOC_STREAM_OPEN_V2           0xC0485606UL   /* 72 bytes */
/* ABI extension: end-of-stream drain (A004 EOS) so the last reordered
 * frames leave the firmware DPB and reach READ_FRAME. 24-byte request. */
#define VCPIOC_STREAM_DRAIN             0xC0185607UL   /* 24 bytes */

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
struct hakios_vcp_stream_drain {
    uint32_t abi_version;
    uint32_t session_id;
    uint32_t flags;        /* must be 0 */
    int32_t  status;       /* out: 0 or negative VCP_ERR_* */
    uint32_t deadline_ms;  /* in: timeout for DRAIN_ACK */
    uint32_t reserved;     /* must be 0 */
};

struct hakios_vcp_stream_open_ext {
    uint32_t abi_version;
    uint32_t codec;        /* HK_VCP_CODEC_H264 */
    uint32_t width;        /* 1280 or 1920 */
    uint32_t height;       /* 720 or 1080 */
    uint32_t bitdepth;     /* 8 */
    uint32_t flags;        /* must be 0 */
    uint64_t extradata_ptr;/* user VA: Annex-B SPS(7)+PPS(8)+[SEI]+IDR(5)... */
    uint32_t extradata_len;/* 12..HK_VCP_STREAM_MAX_AU_BYTES */
    uint32_t session_id;   /* out: 1 on success */
    uint32_t state;        /* out: HK_VCP_STREAM_STATE_* */
    int32_t  status;       /* out: 0 or negative VCP_ERR_* */
    uint32_t reserved;     /* must be 0 */
};

struct hakios_vcp_stream_open_v2 {
    uint32_t abi_version;    /* HAKIOS_VCP_STREAM_OPEN_V2_ABI */
    uint32_t codec;          /* HK_VCP_CODEC_H264=0, HK_VCP_CODEC_HEVC=1 */
    uint32_t width;          /* 1920 H.264 / 1280 HEVC */
    uint32_t height;         /* 1080 H.264 / 720 HEVC */
    uint32_t bitdepth;       /* 8 H.264 / 10 HEVC */
    uint32_t flags;          /* must be 0 */
    uint64_t extradata_ptr;  /* user VA: Annex-B parameter sets + first IRAP/AU */
    uint32_t extradata_len;  /* 12..65536 */
    uint32_t session_id;     /* out: 1 on success */
    uint32_t state;          /* out: HK_VCP_STREAM_STATE_* */
    int32_t  status;         /* out: 0 or negative VCP_ERR_* */
    uint32_t fourcc;         /* out: decoder output fourcc (from VSI) */
    uint32_t pic_w;          /* out */
    uint32_t pic_h;          /* out */
    uint32_t buf_w;          /* out */
    uint32_t buf_h;          /* out */
    uint32_t raw_bytes;      /* out: fb_probe_bytes / visible FB bytes */
};

#define HK_VCP_STREAM_OUT_DMA_PENDING   (1u << 0)
#define HK_VCP_STREAM_OUT_ENGINE_HELD   (1u << 1)
#define HK_VCP_STREAM_OUT_VDE0_ON       (1u << 2)
#define HK_VCP_STREAM_OUT_VDE1_ON       (1u << 3)

/*
 * Pure Annex-B helpers shared by the kernel validator and host ABI tests.
 * Return 1/0 (or 0/1 for "has param set") so this header needs no errno.h.
 */
#if defined(__GNUC__) || defined(__clang__)
#define HK_VCP_HDR_UNUSED __attribute__((unused))
#else
#define HK_VCP_HDR_UNUSED
#endif

/* Advance *off past a NAL unit that starts at *off (with a 3 or 4 byte start
 * code) to the next start code or len.  Returns 0 on malformed framing. */
static inline HK_VCP_HDR_UNUSED int
hk_vcp_annexb_skip_nal(const uint8_t *buf, uint32_t len, uint32_t *off, uint32_t sc)
{
	uint32_t p = *off + sc;
	while (p < len) {
		if (p + 2u < len && buf[p] == 0u && buf[p + 1u] == 0u) {
			if (buf[p + 2u] == 1u) break; /* 3-byte start code */
			if (buf[p + 2u] == 0u && p + 3u < len && buf[p + 3u] == 1u) break;
			if (buf[p + 2u] == 3u) { p += 3u; continue; } /* emulation prevention */
		}
		p++;
	}
	*off = p;
	return 1;
}

static inline HK_VCP_HDR_UNUSED int
hk_vcp_stream_ext_validate_h264(const uint8_t *buf, uint32_t len)
{
	if (!buf || len < 12u || len > HK_VCP_STREAM_MAX_AU_BYTES) return 0;
	uint32_t off = 0u;
	int have_sps = 0, have_pps = 0, have_idr = 0;
	while (off < len) {
		uint32_t sc;
		if (off + 4u <= len && buf[off] == 0u && buf[off + 1u] == 0u &&
		    buf[off + 2u] == 0u && buf[off + 3u] == 1u) sc = 4u;
		else if (off + 3u <= len && buf[off] == 0u && buf[off + 1u] == 0u &&
		    buf[off + 2u] == 1u) sc = 3u;
		else return 0;
		/* Reject an empty NAL and stray trailing start codes. */
		if (off + sc >= len) return 0;
		uint8_t hdr = buf[off + sc];
		if (hdr & 0x80u) return 0; /* forbidden_zero_bit */
		uint8_t nt = hdr & 0x1fu;
		if (nt == 7u) { /* SPS: must be first and appear once */
			if (have_sps || have_pps || have_idr) return 0;
			have_sps = 1;
		} else if (nt == 8u) { /* PPS: exactly after SPS, before IDR */
			if (!have_sps || have_pps || have_idr) return 0;
			have_pps = 1;
		} else if (nt == 6u || nt == 9u) { /* SEI / AUD: only after SPS+PPS */
			if (!have_pps) return 0;
		} else if (nt == 5u) { /* IDR */
			if (!have_pps) return 0;
			have_idr = 1;
		} else if (nt == 1u) { /* non-IDR VCL: only after first IDR */
			if (!have_idr) return 0;
		} else {
			return 0;
		}
		hk_vcp_annexb_skip_nal(buf, len, &off, sc);
	}
	return (have_sps && have_pps && have_idr) ? 1 : 0;
}

static inline HK_VCP_HDR_UNUSED int
hk_vcp_stream_ext_validate_hevc(const uint8_t *buf, uint32_t len)
{
	if (!buf || len < 12u || len > HK_VCP_STREAM_MAX_AU_BYTES) return 0;
	uint32_t off = 0u;
	int have_vps = 0, have_sps = 0, have_pps = 0, have_irap = 0;
	while (off < len) {
		uint32_t sc;
		if (off + 4u <= len && buf[off] == 0u && buf[off + 1u] == 0u &&
		    buf[off + 2u] == 0u && buf[off + 3u] == 1u) sc = 4u;
		else if (off + 3u <= len && buf[off] == 0u && buf[off + 1u] == 0u &&
		    buf[off + 2u] == 1u) sc = 3u;
		else return 0;
		if (off + sc + 2u > len) return 0; /* need 2-byte HEVC NAL header */
		uint8_t b0 = buf[off + sc];
		if (b0 & 0x80u) return 0; /* forbidden_zero_bit */
		uint8_t nt = (uint8_t)((b0 >> 1) & 0x3fu);
		if (nt == 32u) { /* VPS */
			if (have_vps || have_sps || have_pps || have_irap) return 0;
			have_vps = 1;
		} else if (nt == 33u) { /* SPS */
			if (!have_vps || have_sps || have_pps || have_irap) return 0;
			have_sps = 1;
		} else if (nt == 34u) { /* PPS */
			if (!have_sps || have_pps || have_irap) return 0;
			have_pps = 1;
		} else if (nt == 35u || nt == 39u) { /* AUD / SEI_PREFIX before IRAP */
			if (!have_pps || have_irap) return 0;
		} else if (nt >= 16u && nt <= 23u) { /* first IRAP */
			if (!have_pps) return 0;
			have_irap = 1;
		} else if (nt <= 31u || nt == 40u) { /* VCL / SEI_SUFFIX after IRAP */
			if (!have_irap) return 0;
		} else {
			return 0;
		}
		hk_vcp_annexb_skip_nal(buf, len, &off, sc);
	}
	return (have_vps && have_sps && have_pps && have_irap) ? 1 : 0;
}

/* Scan an Annex-B AU for in-band parameter sets (H.264 SPS/PPS 7/8 or HEVC
 * VPS/SPS/PPS 32/33/34).  Non-Annex-B buffers are not rejected here. */
static inline HK_VCP_HDR_UNUSED int
hk_vcp_au_has_param_set(uint32_t codec, const uint8_t *buf, uint32_t len)
{
	if (!buf || len < 3u) return 0;
	if (!(len >= 4u && buf[0] == 0u && buf[1] == 0u && buf[2] == 0u && buf[3] == 1u) &&
	    !(buf[0] == 0u && buf[1] == 0u && buf[2] == 1u))
		return 0;
	uint32_t off = 0u;
	while (off < len) {
		uint32_t sc;
		if (off + 4u <= len && buf[off] == 0u && buf[off + 1u] == 0u &&
		    buf[off + 2u] == 0u && buf[off + 3u] == 1u) sc = 4u;
		else if (off + 3u <= len && buf[off] == 0u && buf[off + 1u] == 0u &&
		    buf[off + 2u] == 1u) sc = 3u;
		else break;
		if (off + sc + (codec == HK_VCP_CODEC_HEVC ? 2u : 1u) > len) break;
		if (codec == HK_VCP_CODEC_HEVC) {
			uint8_t nt = (uint8_t)((buf[off + sc] >> 1) & 0x3fu);
			if (nt == 32u || nt == 33u || nt == 34u) return 1;
		} else {
			uint8_t nt = buf[off + sc] & 0x1fu;
			if (nt == 7u || nt == 8u) return 1;
		}
		hk_vcp_annexb_skip_nal(buf, len, &off, sc);
	}
	return 0;
}

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(struct hakios_vcp_stream_open) == 40u, "open ABI size mismatch");
_Static_assert(sizeof(struct hakios_vcp_stream_submit) == 56u, "submit ABI size mismatch");
_Static_assert(sizeof(struct hakios_vcp_stream_close) == 32u, "close ABI size mismatch");
_Static_assert(sizeof(struct hakios_vcp_stream_read_frame) == 56u, "read_frame ABI size mismatch");
_Static_assert(sizeof(struct hakios_vcp_stream_open_ext) == 56u, "open_ext ABI size mismatch");
_Static_assert(sizeof(struct hakios_vcp_stream_open_v2) == 72u, "open_v2 ABI size mismatch");
#endif

#endif /* HAKIOS_MT6895_VCP_IOCTL_H */
