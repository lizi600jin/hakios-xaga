#include "hakios.mt6895_mali_scache.h"
#ifdef KERNEL
#include <libkern/libkern.h>
#else
#include <stdio.h>
#endif

void hakios_mali_scache_init(hk_mali_scache_t *c, uint32_t gpu_id) {
    if (!c) return;
    *c = (hk_mali_scache_t){
        .gpu_id = gpu_id ? gpu_id : HK_MALI_G610_GPU_ID,
        .guard_sig_mask = HK_MALI_GUARD_SIG_MASK,
        .disp_hz_clamp = 0u,
        .ro_locked = true
    };
}

uint64_t hakios_mali_scache_make_key(uint32_t gpu_id, hk_mali_stage_t stage, uint64_t nir_hash) {
    uint64_t h = nir_hash ^ ((uint64_t)gpu_id << 32) ^ ((uint64_t)stage * 0x9e3779b97f4a7c15ULL);
    h ^= (h >> 30); h *= 0xbf58476d1ce4e5b9ULL;
    h ^= (h >> 27); h *= 0x94d049bb133111ebULL;
    h ^= (h >> 31);
    return h ? h : 1ULL;
}

bool hakios_mali_scache_is_quarantined(hk_mali_scache_t *c, uint64_t key_hash) {
    if (!c || key_hash == 0u) return false;
    for (uint32_t i = 0u; i < HK_MALI_Q_SLOTS; i++) {
        if (c->quarantine[i].active && c->quarantine[i].key_hash == key_hash) {
            c->quarantine_hits++;
            return true;
        }
    }
    return false;
}

bool hakios_mali_scache_lookup(hk_mali_scache_t *c, uint64_t key_hash, uint32_t *out_bytes) {
    if (!c || key_hash == 0u) return false;
    c->tick++;
    for (uint32_t i = 0u; i < HK_MALI_SCACHE_SLOTS; i++) {
        if (c->entries[i].valid && c->entries[i].key_hash == key_hash) {
            c->entries[i].last_use_tick = c->tick;
            c->hits++;
            c->saved_compile_us += c->entries[i].compile_us;
            if (out_bytes) *out_bytes = c->entries[i].bin_bytes;
            return true;
        }
    }
    c->misses++;
    return false;
}

bool hakios_mali_scache_insert(hk_mali_scache_t *c, uint64_t key_hash, hk_mali_stage_t stage,
                               uint32_t bin_bytes, uint32_t compile_us) {
    if (!c || key_hash == 0u || bin_bytes == 0u) return false;
    c->tick++;
    uint32_t victim = 0u, oldest = 0xffffffffu;
    for (uint32_t i = 0u; i < HK_MALI_SCACHE_SLOTS; i++) {
        if (!c->entries[i].valid || c->entries[i].key_hash == key_hash) {
            victim = i; oldest = 0u; break;
        }
        if (c->entries[i].last_use_tick < oldest) {
            oldest = c->entries[i].last_use_tick; victim = i;
        }
    }
    if (c->entries[victim].valid && c->entries[victim].key_hash != key_hash) c->evictions++;
    c->entries[victim] = (hk_mali_scache_entry_t){
        .key_hash = key_hash, .bin_bytes = bin_bytes, .compile_us = compile_us,
        .last_use_tick = c->tick, .stage = (uint8_t)stage, .valid = true
    };
    return true;
}

bool hakios_mali_scache_record_fault(hk_mali_scache_t *c, uint64_t key_hash, uint32_t sig_num) {
    if (!c || key_hash == 0u || sig_num >= 32u) return false;
    if ((c->guard_sig_mask & (1u << sig_num)) == 0u) return false;
    c->fault_caught++;
    uint32_t slot = 0u;
    for (uint32_t i = 0u; i < HK_MALI_Q_SLOTS; i++) {
        if (c->quarantine[i].active && c->quarantine[i].key_hash == key_hash) {
            c->quarantine[i].last_sig = sig_num; c->quarantine[i].fault_count++;
            return true;
        }
        if (!c->quarantine[i].active) { slot = i; break; }
        slot = i;
    }
    c->quarantine[slot] = (hk_mali_quarantine_t){
        .key_hash = key_hash, .last_sig = sig_num, .fault_count = 1u, .active = true
    };
    return true;
}

int hakios_mali_scache_format_status(const hk_mali_scache_t *c, char *buf, uint32_t bufsz) {
    if (!c || !buf || bufsz == 0u) return -1;
    return snprintf(buf, bufsz,
        "mali_scache: gpu=0x%x sigmask=0x%x hit=%u miss=%u evict=%u fault=%u qhit=%u saved_us=%llu hz_clamp=%u ro=%u\n",
        c->gpu_id, c->guard_sig_mask, c->hits, c->misses, c->evictions, c->fault_caught,
        c->quarantine_hits, (unsigned long long)c->saved_compile_us,
        c->disp_hz_clamp, c->ro_locked ? 1u : 0u);
}
