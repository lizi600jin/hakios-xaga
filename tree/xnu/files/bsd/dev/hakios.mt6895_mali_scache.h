#ifndef HAKIOS_MT6895_MALI_SCACHE_H
#define HAKIOS_MT6895_MALI_SCACHE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HK_MALI_G610_GPU_ID     0xa8670004u
#define HK_MALI_SCACHE_SLOTS    64u
#define HK_MALI_Q_SLOTS         16u
#define HK_MALI_GUARD_SIG_MASK  ((1u << 5) | (1u << 6) | (1u << 4) | (1u << 11) | (1u << 10)) /* TRAP/ABRT/ILL/SEGV/BUS */

typedef enum {
    HK_MALI_STAGE_VERT = 1,
    HK_MALI_STAGE_FRAG = 2,
    HK_MALI_STAGE_COMP = 3
} hk_mali_stage_t;

typedef struct {
    uint64_t key_hash;
    uint32_t bin_bytes;
    uint32_t compile_us;
    uint32_t last_use_tick;
    uint8_t  stage;
    bool     valid;
} hk_mali_scache_entry_t;

typedef struct {
    uint64_t key_hash;
    uint32_t last_sig;
    uint32_t fault_count;
    bool     active;
} hk_mali_quarantine_t;

typedef struct {
    uint32_t gpu_id;
    uint32_t guard_sig_mask;
    uint32_t tick;
    uint32_t hits;
    uint32_t misses;
    uint32_t evictions;
    uint32_t quarantine_hits;
    uint32_t fault_caught;
    uint64_t saved_compile_us;
    uint32_t disp_hz_clamp;
    bool     ro_locked;
    hk_mali_scache_entry_t entries[HK_MALI_SCACHE_SLOTS];
    hk_mali_quarantine_t   quarantine[HK_MALI_Q_SLOTS];
} hk_mali_scache_t;

void     hakios_mali_scache_init(hk_mali_scache_t *c, uint32_t gpu_id);
uint64_t hakios_mali_scache_make_key(uint32_t gpu_id, hk_mali_stage_t stage, uint64_t nir_hash);
bool     hakios_mali_scache_is_quarantined(hk_mali_scache_t *c, uint64_t key_hash);
bool     hakios_mali_scache_lookup(hk_mali_scache_t *c, uint64_t key_hash, uint32_t *out_bytes);
bool     hakios_mali_scache_insert(hk_mali_scache_t *c, uint64_t key_hash, hk_mali_stage_t stage,
                                   uint32_t bin_bytes, uint32_t compile_us);
bool     hakios_mali_scache_record_fault(hk_mali_scache_t *c, uint64_t key_hash, uint32_t sig_num);
int      hakios_mali_scache_format_status(const hk_mali_scache_t *c, char *buf, uint32_t bufsz);

#ifdef __cplusplus
}
#endif
#endif
