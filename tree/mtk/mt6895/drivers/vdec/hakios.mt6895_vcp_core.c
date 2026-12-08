#include "hakios.mt6895_vcp_core.h"

#include <string.h>

static const uint32_t kVcpMemTblSizes[VCP_SHARE_REGION_COUNT] = {
	0x78000u,
	0x08000u,
	0x180000u,
	0x00400u,
	0x00400u,
	0x00400u,
	0x00400u,
	0x100000u,
};

/*
 * Exact 6 type=1 protected domains registered on first attach in matching
 * mtk_iommu.ko (5.10.198, SHA256 d778f24c..., offset 0x47c0..0x487c; Sol R17-6 §3.1).
 */
static const struct vcp_hyp_rule_desc kVcpHypRules[VCP_HYP_RULE_COUNT] = {
	{ 3u, 0x108000000ull, 0x04000000ull },
	{ 4u, 0x10c000000ull, 0x04000000ull },
	{ 5u, 0x110000000ull, 0x20000000ull },
	{ 6u, 0x130000000ull, 0x20000000ull },
	{ 7u, 0x150000000ull, 0x10000000ull },
	{ 8u, 0x160000000ull, 0x10000000ull },
};

const struct vcp_hyp_rule_desc *
vcp_hyp_rules_table(uint32_t *out_count)
{
	if (out_count != NULL) {
		*out_count = VCP_HYP_RULE_COUNT;
	}
	return kVcpHypRules;
}

int
vcp_encode_hyp_rule(uint64_t base, uint64_t size, uint32_t *out_pfn, uint32_t *out_pages)
{
	if (out_pfn == NULL || out_pages == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (size == 0ull || (base & (VCP_PAGE_4K - 1ull)) != 0ull ||
	    (size & (VCP_PAGE_4K - 1ull)) != 0ull) {
		return VCP_ERR_ALIGN;
	}
	if (base > UINT64_MAX - size || base + size > VCP_IOVA_MAX_34BIT) {
		return VCP_ERR_RANGE;
	}
	uint64_t pfn = base >> 12;
	uint64_t pages = size >> 12;
	if (pfn > 0xffffffffull || pages > 0xffffffffull) {
		return VCP_ERR_RANGE;
	}
	*out_pfn = (uint32_t)pfn;
	*out_pages = (uint32_t)pages;
	return VCP_OK;
}

uint32_t
vcp_mtk_pa_ext_bits(uint64_t pa)
{
	/* Sol R17-4 §5.1: PA32 -> bit9, PA33 -> bit4, PA34 -> bit5 */
	return (uint32_t)(((pa >> 23) & 0x200ull) | ((pa >> 29) & 0x30ull));
}

int
vcp_encode_pt_base(uint64_t pgd_pa, uint32_t *out_reg)
{
	if (out_reg == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (pgd_pa == 0ull || pgd_pa >= VCP_TABLE_PA_MAX_32BIT) {
		return VCP_ERR_RANGE;
	}
	if ((pgd_pa & (VCP_PGD_BYTES - 1ull)) != 0ull) {
		return VCP_ERR_ALIGN;
	}
	*out_reg = (uint32_t)pgd_pa & 0xffffff80u;
	return VCP_OK;
}

int
vcp_encode_ivrp_paddr(uint64_t scratch_pa, uint32_t *out_reg)
{
	if (out_reg == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (scratch_pa == 0ull || scratch_pa >= VCP_DATA_PA_MAX_35BIT) {
		return VCP_ERR_RANGE;
	}
	if ((scratch_pa & (VCP_PAGE_4K - 1ull)) != 0ull) {
		return VCP_ERR_ALIGN;
	}
	*out_reg = (uint32_t)((scratch_pa & 0xfffff000ull) | (scratch_pa >> 32));
	return VCP_OK;
}

int
vcp_encode_l1_table(uint64_t l2_pa, uint32_t *out_pte)
{
	if (out_pte == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (l2_pa == 0ull || l2_pa >= VCP_TABLE_PA_MAX_32BIT) {
		return VCP_ERR_RANGE;
	}
	if ((l2_pa & (VCP_L2_BYTES - 1ull)) != 0ull) {
		return VCP_ERR_ALIGN;
	}
	*out_pte = ((uint32_t)l2_pa & 0xfffffc00u) | VCP_L1_TABLE_FLAGS;
	return VCP_OK;
}

int
vcp_encode_l2_small(uint64_t data_pa, bool cacheable, uint32_t *out_pte)
{
	if (out_pte == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (data_pa == 0ull || data_pa >= VCP_DATA_PA_MAX_35BIT) {
		return VCP_ERR_RANGE;
	}
	if ((data_pa & (VCP_PAGE_4K - 1ull)) != 0ull) {
		return VCP_ERR_ALIGN;
	}
	uint32_t flags = cacheable ? VCP_L2_SMALL_CACHE_FLAGS : VCP_L2_SMALL_NC_FLAGS;
	*out_pte = ((uint32_t)data_pa & 0xfffff000u) | vcp_mtk_pa_ext_bits(data_pa) | flags;
	return VCP_OK;
}

int
vcp_encode_tlbi_va(uint64_t iova, uint32_t *out_reg)
{
	if (out_reg == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (iova >= VCP_IOVA_MAX_34BIT) {
		return VCP_ERR_RANGE;
	}
	*out_reg = (uint32_t)((iova & 0xfffff000ull) | (iova >> 32));
	return VCP_OK;
}

int
vcp_pack_iova(uint64_t iova, uint32_t *out_word)
{
	if (out_word == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if ((iova & 0xfull) != 0ull) {
		return VCP_ERR_ALIGN;
	}
	if (iova >= (1ull << 36)) {
		return VCP_ERR_RANGE;
	}
	*out_word = (uint32_t)iova | (uint32_t)((iova >> 32) & 0xfull);
	return VCP_OK;
}

uint64_t
vcp_unpack_iova(uint32_t word)
{
	return ((uint64_t)(word & 0xfffffff0u)) | (((uint64_t)(word & 0xfu)) << 32);
}

bool
vcp_spm_mmproc_is_awake_sram_on(uint32_t pwr_con)
{
	/*
	 * Sol R17-3 §B1: 0xc000224d is ON + SRAM ON!
	 * bit31:30 = 11 (power ACKs), bit13 = 1 (SRAM_SLP_ACK on polarity=1),
	 * bit9 = 1 (SRAM_SLP on polarity=1), bit6 = 1 (SRAM_ISOINT_B),
	 * bit5 = 0 (SRAM_CLKISO), bit4 = 0 (PWR_CLK_DIS), bit3:2 = 11 (PWR_ON),
	 * bit1 = 0 (PWR_ISO), bit0 = 1 (PWR_RST_B).
	 */
	const uint32_t must_set = (3u << 30) | (1u << 13) | (1u << 9) | (1u << 6) | (3u << 2) | 1u;
	const uint32_t must_clr = (1u << 5) | (1u << 4) | (1u << 1);
	return ((pwr_con & must_set) == must_set) && ((pwr_con & must_clr) == 0u);
}

bool
vcp_spm_mminfra_is_on(uint32_t pwr_con)
{
	const uint32_t must_set = (3u << 30) | (3u << 2) | 1u;
	const uint32_t must_clr = (1u << 4) | (1u << 1);
	return ((pwr_con & must_set) == must_set) && ((pwr_con & must_clr) == 0u);
}

bool
vcp_bclk_is_on(uint32_t mminfra_cg0)
{
	return (mminfra_cg0 & (1u << 2)) == 0u;
}

int
vcp_layout_dom7_regions(struct vcp_share_region out[VCP_SHARE_REGION_COUNT],
    uint64_t *out_min_iova, uint64_t *out_span, uint32_t *out_packed)
{
	if (out == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	uint64_t cur = VCP_DOM7_IOVA_BASE;
	for (uint32_t i = 0; i < VCP_SHARE_REGION_COUNT; i++) {
		uint32_t payload = kVcpMemTblSizes[i];
		uint32_t mapped = (payload + VCP_PAGE_4K - 1u) & ~(VCP_PAGE_4K - 1u);
		if (cur < VCP_DOM7_IOVA_BASE || cur + mapped > VCP_DOM7_IOVA_END) {
			return VCP_ERR_RANGE;
		}
		memset(&out[i], 0, sizeof(out[i]));
		out[i].mem_id = i;
		out[i].payload_bytes = payload;
		out[i].mapped_bytes = mapped;
		out[i].iova = cur;
		cur += mapped;
	}
	uint64_t span = cur - VCP_DOM7_IOVA_BASE;
	uint32_t packed = 0u;
	int rc = vcp_pack_iova(VCP_DOM7_IOVA_BASE, &packed);
	if (rc != VCP_OK) {
		return rc;
	}
	if (out_min_iova != NULL) *out_min_iova = VCP_DOM7_IOVA_BASE;
	if (out_span != NULL) *out_span = span;
	if (out_packed != NULL) *out_packed = packed;
	return VCP_OK;
}

int
vcp_pt_init(struct vcp_pt_pool *pool, uint64_t pgd_pa, uint32_t *pgd_va,
    uint64_t l2_base_pa, uint8_t *l2_base_va, uint32_t l2_capacity,
    uint64_t scratch_pa, void *scratch_va, uint32_t scratch_bytes)
{
	if (pool == NULL || pgd_va == NULL || l2_base_va == NULL || scratch_va == NULL ||
	    l2_capacity == 0u || l2_capacity > VCP_MAX_L2_TABLES || scratch_bytes < VCP_PAGE_4K) {
		return VCP_ERR_BAD_ARG;
	}
	uint32_t tmp = 0u;
	int rc = vcp_encode_pt_base(pgd_pa, &tmp);
	if (rc != VCP_OK) return rc;
	rc = vcp_encode_ivrp_paddr(scratch_pa, &tmp);
	if (rc != VCP_OK) return rc;
	if (l2_base_pa == 0ull || (l2_base_pa & (VCP_L2_BYTES - 1ull)) != 0ull) {
		return VCP_ERR_ALIGN;
	}
	uint64_t l2_total = (uint64_t)l2_capacity * VCP_L2_BYTES;
	if (l2_base_pa > VCP_TABLE_PA_MAX_32BIT - l2_total) {
		return VCP_ERR_RANGE;
	}
	/* Reject overlap between PGD, L2 arena, and IVRP scratch */
	uint64_t pgd_end = pgd_pa + VCP_PGD_BYTES;
	uint64_t l2_end = l2_base_pa + l2_total;
	uint64_t scr_end = scratch_pa + scratch_bytes;
	if ((pgd_pa < l2_end && l2_base_pa < pgd_end) ||
	    (pgd_pa < scr_end && scratch_pa < pgd_end) ||
	    (l2_base_pa < scr_end && scratch_pa < l2_end)) {
		return VCP_ERR_OVERLAP;
	}

	memset(pool, 0, sizeof(*pool));
	pool->pgd_pa = pgd_pa;
	pool->pgd_va = pgd_va;
	pool->l2_base_pa = l2_base_pa;
	pool->l2_base_va = l2_base_va;
	pool->l2_capacity = l2_capacity;
	pool->scratch_pa = scratch_pa;
	pool->scratch_va = scratch_va;
	pool->scratch_bytes = scratch_bytes;

	memset(pgd_va, 0, VCP_PGD_BYTES);
	memset(l2_base_va, 0, (size_t)l2_total);
	memset(scratch_va, 0, scratch_bytes);
	return VCP_OK;
}

static uint32_t *
vcp_pt_find_l2_va(const struct vcp_pt_pool *pool, uint32_t l1_idx, uint64_t *out_l2_pa)
{
	for (uint32_t i = 0; i < pool->l2_used; i++) {
		if (pool->l2_l1_index[i] == l1_idx) {
			if (out_l2_pa != NULL) {
				*out_l2_pa = pool->l2_base_pa + (uint64_t)i * VCP_L2_BYTES;
			}
			return (uint32_t *)(pool->l2_base_va + (size_t)i * VCP_L2_BYTES);
		}
	}
	return NULL;
}

static int
vcp_pt_map_4k_in_aperture(struct vcp_pt_pool *pool, uint64_t iova, uint64_t data_pa,
    bool cacheable, uint64_t min_iova, uint64_t max_iova, const struct vcp_hw_ops *ops)
{
	if (pool == NULL || pool->pgd_va == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if ((iova & (VCP_PAGE_4K - 1ull)) != 0ull) {
		return VCP_ERR_ALIGN;
	}
	if (min_iova >= max_iova || max_iova > VCP_IOVA_MAX_34BIT ||
	    iova < min_iova || iova >= max_iova) {
		return VCP_ERR_RANGE;
	}

	uint32_t l2_pte = 0u;
	int rc = vcp_encode_l2_small(data_pa, cacheable, &l2_pte);
	if (rc != VCP_OK) {
		return rc;
	}

	uint32_t l1_idx = (uint32_t)((iova >> 20) & 0x3fffull);
	uint32_t l2_idx = (uint32_t)((iova >> 12) & 0xffull);
	uint64_t l2_pa = 0ull;
	uint32_t *l2_va = vcp_pt_find_l2_va(pool, l1_idx, &l2_pa);
	bool new_l2 = false;

	if (l2_va == NULL) {
		if (pool->pgd_va[l1_idx] != 0u) {
			return VCP_ERR_OVERLAP;
		}
		if (pool->l2_used >= pool->l2_capacity) {
			return VCP_ERR_NOMEM;
		}
		uint32_t slot = pool->l2_used;
		l2_pa = pool->l2_base_pa + (uint64_t)slot * VCP_L2_BYTES;
		l2_va = (uint32_t *)(pool->l2_base_va + (size_t)slot * VCP_L2_BYTES);
		memset(l2_va, 0, VCP_L2_BYTES);
		pool->l2_l1_index[slot] = (uint16_t)l1_idx;
		pool->l2_used++;
		new_l2 = true;
	}

	if (l2_va[l2_idx] != 0u) {
		return VCP_ERR_OVERLAP;
	}

	/* Sol R17-4 §6.1: write L2 leaf + PoC clean BEFORE publishing L1 table pointer! */
	l2_va[l2_idx] = l2_pte;
	if (ops != NULL && ops->dcache_clean != NULL) {
		ops->dcache_clean(ops->ctx, new_l2 ? (void *)l2_va : (void *)&l2_va[l2_idx],
		    new_l2 ? VCP_L2_BYTES : sizeof(uint32_t));
	}

	if (new_l2) {
		uint32_t l1_pte = 0u;
		rc = vcp_encode_l1_table(l2_pa, &l1_pte);
		if (rc != VCP_OK) {
			l2_va[l2_idx] = 0u;
			pool->l2_used--;
			return rc;
		}
		pool->pgd_va[l1_idx] = l1_pte;
		if (ops != NULL && ops->dcache_clean != NULL) {
			ops->dcache_clean(ops->ctx, &pool->pgd_va[l1_idx], sizeof(uint32_t));
		}
	}
	return VCP_OK;
}

int
vcp_pt_map_4k(struct vcp_pt_pool *pool, uint64_t iova, uint64_t data_pa, bool cacheable,
    const struct vcp_hw_ops *ops)
{
	return vcp_pt_map_4k_in_aperture(pool, iova, data_pa, cacheable,
	    VCP_DOM7_IOVA_BASE, VCP_DOM7_IOVA_END, ops);
}

int
vcp_pt_unmap_4k(struct vcp_pt_pool *pool, uint64_t iova, const struct vcp_hw_ops *ops)
{
	if (pool == NULL || pool->pgd_va == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if ((iova & (VCP_PAGE_4K - 1ull)) != 0ull) {
		return VCP_ERR_ALIGN;
	}
	if (iova < VCP_DOM7_IOVA_BASE || iova >= VCP_DOM7_IOVA_END) {
		return VCP_ERR_RANGE;
	}
	uint32_t l1_idx = (uint32_t)((iova >> 20) & 0x3fffull);
	uint32_t l2_idx = (uint32_t)((iova >> 12) & 0xffull);
	uint32_t *l2_va = vcp_pt_find_l2_va(pool, l1_idx, NULL);
	if (l2_va == NULL) {
		return VCP_ERR_RANGE;
	}
	l2_va[l2_idx] = 0u;
	if (ops != NULL && ops->dcache_clean != NULL) {
		ops->dcache_clean(ops->ctx, &l2_va[l2_idx], sizeof(uint32_t));
	}
	return VCP_OK;
}

int
vcp_pt_walk_4k(const struct vcp_pt_pool *pool, uint64_t iova, uint64_t *out_pa,
    uint32_t *out_l1, uint32_t *out_l2)
{
	if (pool == NULL || pool->pgd_va == NULL || out_pa == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (iova >= VCP_IOVA_MAX_34BIT) {
		return VCP_ERR_RANGE;
	}
	uint32_t l1_idx = (uint32_t)((iova >> 20) & 0x3fffull);
	uint32_t l2_idx = (uint32_t)((iova >> 12) & 0xffull);
	uint32_t l1 = pool->pgd_va[l1_idx];
	if (out_l1 != NULL) *out_l1 = l1;
	if ((l1 & 0x3u) != 0x1u) {
		return VCP_ERR_RANGE;
	}
	uint64_t l2_pa = (uint64_t)(l1 & 0xfffffc00u);
	uint64_t found_pa = 0ull;
	uint32_t *l2_va = vcp_pt_find_l2_va(pool, l1_idx, &found_pa);
	if (l2_va == NULL || found_pa != l2_pa) {
		return VCP_ERR_RANGE;
	}
	uint32_t l2 = l2_va[l2_idx];
	if (out_l2 != NULL) *out_l2 = l2;
	if ((l2 & 0x3u) != 0x2u) {
		return VCP_ERR_RANGE;
	}
	uint64_t pa = (uint64_t)(l2 & 0xfffff000u);
	if (l2 & 0x200u) pa |= (1ull << 32);
	if (l2 & 0x010u) pa |= (1ull << 33);
	if (l2 & 0x020u) pa |= (1ull << 34);
	*out_pa = pa | (iova & 0xfffull);
	return VCP_OK;
}

static int
vcp_poll_cpe_done(const struct vcp_hw_ops *ops, uint32_t timeout_us)
{
	uint64_t start = ops->now_us(ops->ctx);
	for (;;) {
		if (ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CPE_DONE) != 0u) {
			ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CPE_DONE, 0u);
			(void)ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CPE_DONE);
			return VCP_OK;
		}
		if (ops->now_us(ops->ctx) - start >= timeout_us) {
			return VCP_ERR_TLBI_TIMEOUT;
		}
		ops->udelay(ops->ctx, 10u);
	}
}

int
vcp_mdp_tlbi_range(const struct vcp_hw_ops *ops, uint64_t start_iova, uint64_t bytes,
    uint32_t timeout_us)
{
	if (ops == NULL || ops->mmio_rd == NULL || ops->mmio_wr == NULL ||
	    ops->udelay == NULL || ops->now_us == NULL || bytes == 0ull ||
	    start_iova > VCP_IOVA_MAX_34BIT - bytes) {
		return VCP_ERR_BAD_ARG;
	}
	uint64_t end_inc = start_iova + bytes - 1ull;
	uint32_t s_reg = 0u, e_reg = 0u;
	int rc = vcp_encode_tlbi_va(start_iova, &s_reg);
	if (rc != VCP_OK) return rc;
	rc = vcp_encode_tlbi_va(end_inc, &e_reg);
	if (rc != VCP_OK) return rc;

	/* Sol R17-4 §6.2: normalize stale CPE_DONE != 0 before issuing new invalidate */
	if (ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CPE_DONE) != 0u) {
		ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CPE_DONE, 0u);
		if (ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CPE_DONE) != 0u) {
			return VCP_ERR_TLBI_TIMEOUT;
		}
	}
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INV_SEL, 3u);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INVLD_START_A, s_reg);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INVLD_END_A, e_reg);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INVALIDATE, 1u);
	return vcp_poll_cpe_done(ops, timeout_us ? timeout_us : 1000u);
}

int
vcp_mdp_tlbi_all(const struct vcp_hw_ops *ops, uint32_t timeout_us)
{
	if (ops == NULL || ops->mmio_rd == NULL || ops->mmio_wr == NULL ||
	    ops->udelay == NULL || ops->now_us == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CPE_DONE) != 0u) {
		ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CPE_DONE, 0u);
		if (ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CPE_DONE) != 0u) {
			return VCP_ERR_TLBI_TIMEOUT;
		}
	}
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INV_SEL, 3u);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INVALIDATE, 2u);
	return vcp_poll_cpe_done(ops, timeout_us ? timeout_us : 1000u);
}

static int64_t
vcp_invoke_smc4(struct vcp_p1a_ctx *ctx, uint64_t fid, uint64_t x1, uint64_t x2, uint64_t x3,
    struct vcp_smc_res *out)
{
	struct vcp_smc_res res = { 0, 0, 0, 0 };
	int64_t sret;
	if (ctx->ops.smc4 != NULL) {
		sret = ctx->ops.smc4(ctx->ops.ctx, fid, x1, x2, x3, &res);
	} else {
		sret = ctx->ops.smc(ctx->ops.ctx, fid, x1, x2, x3, &res.r0, &res.r1);
	}
	ctx->last_smc_fid = fid;
	ctx->last_smc_r0 = res.r0;
	ctx->last_smc_r1 = res.r1;
	ctx->last_smc_r2 = res.r2;
	ctx->last_smc_r3 = res.r3;
	if (out != NULL) {
		*out = res;
	}
	return sret;
}

static int
vcp_call_smc(struct vcp_p1a_ctx *ctx, uint64_t fid, uint64_t x1, uint64_t x2, uint64_t x3,
    uint64_t *out_r0, uint64_t *out_r1)
{
	struct vcp_smc_res res = { 0, 0, 0, 0 };
	int64_t sret = vcp_invoke_smc4(ctx, fid, x1, x2, x3, &res);
	if (out_r0 != NULL) *out_r0 = res.r0;
	if (out_r1 != NULL) *out_r1 = res.r1;
	return (sret == 0 && res.r0 == 0ull) ? VCP_OK : VCP_ERR_SMC;
}

int
vcp_p1a_snapshot_ro(struct vcp_p1a_ctx *ctx)
{
	if (ctx == NULL || ctx->ops.mmio_rd == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	const struct vcp_hw_ops *ops = &ctx->ops;
	ctx->last_spm_mminfra = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
	ctx->last_spm_mmproc = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_MM_PROC_OFF);
	ctx->last_mminfra_cg0 = ops->mmio_rd(ops->ctx, VCP_MMINFRA_CFG_BASE + VCP_MMINFRA_CG0_STA_OFF);
	ctx->last_topckgen_cfg2 = ops->mmio_rd(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_OFF);
	ctx->last_mdp_pt_base = 0xffffffffu;
	if (ctx->state == VCP_ST_OFF) {
		ctx->state = VCP_ST_SNAPSHOT_RO;
	}
	if (!vcp_spm_mminfra_is_on(ctx->last_spm_mminfra) ||
	    !vcp_spm_mmproc_is_awake_sram_on(ctx->last_spm_mmproc) ||
	    !vcp_bclk_is_on(ctx->last_mminfra_cg0)) {
		ctx->last_error = VCP_ERR_NOT_READY;
		return VCP_ERR_NOT_READY;
	}
	ctx->last_mdp_pt_base = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE);
	ctx->last_error = VCP_OK;
	return VCP_OK;
}

int
vcp_p1a_query_hyp_only(struct vcp_p1a_ctx *ctx)
{
	if (ctx == NULL || ctx->ops.mmio_rd == NULL || ctx->ops.smc == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (ctx->state == VCP_ST_QUARANTINED) {
		return VCP_ERR_QUARANTINED;
	}
	int rc = vcp_p1a_snapshot_ro(ctx);
	if (rc != VCP_OK) {
		return rc;
	}
	/*
	 * Sol R17-5 #2: 0xbb00ffa4 takes x1..x7 = 0 BEFORE touching pool or bank0.
	 * Accept ONLY a0 == 0 as normal mode; stop on 1 (hyp) or any other value (incl. -1).
	 */
	struct vcp_smc_res qres = { 0, 0, 0, 0 };
	int64_t sret = vcp_invoke_smc4(ctx, VCP_SMC_IOMMU_HYP_QUERY, 0, 0, 0, &qres);
	ctx->last_hyp_r0 = qres.r0;
	if (sret != 0 || qres.r0 != 0ull) {
		ctx->last_error = (qres.r0 == 1ull) ? VCP_ERR_HYP_UNSUPPORTED : VCP_ERR_SMC;
		return ctx->last_error;
	}
	ctx->last_error = VCP_OK;
	return VCP_OK;
}

static int
vcp_p1a_check_ro_guards(struct vcp_p1a_ctx *ctx)
{
	const struct vcp_hw_ops *ops = &ctx->ops;
	if (ops->mmio_rd == NULL || ops->mmio_wr == NULL || ops->smc == NULL ||
	    ops->dcache_clean == NULL || ops->udelay == NULL || ops->now_us == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	int rc = vcp_p1a_snapshot_ro(ctx);
	if (rc != VCP_OK) {
		return rc;
	}
	/* Require MDP IOMMU normal bank0 to be unowned/idle (PT_BASE == 0) before takeover */
	if (ctx->last_mdp_pt_base != 0u) {
		return VCP_ERR_NOT_READY;
	}
	ctx->state = VCP_ST_OWNED_CLOCK_PD;
	return VCP_OK;
}

static int
vcp_mmup_switch_0_to_5(struct vcp_p1a_ctx *ctx)
{
	/*
	 * Sol R17-3 §B4 & R17-5 #5: stock vcp_set_clk performs a single masked 0->5 switch
	 * (26m -> mainpll_d3) for status sync before RESET_RELEASE without touching other muxes.
	 */
	const struct vcp_hw_ops *ops = &ctx->ops;
	uint32_t cfg = ops->mmio_rd(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_OFF);
	if ((cfg & VCP_MMUP_GATE_BIT) != 0u) {
		ops->mmio_wr(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_CLR_OFF, VCP_MMUP_GATE_BIT);
		ops->mmio_wr(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_UPD0_OFF, VCP_MMUP_UPD_BIT);
		cfg = ops->mmio_rd(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_OFF);
		if ((cfg & VCP_MMUP_GATE_BIT) != 0u) {
			return VCP_ERR_NOT_READY;
		}
	}
	/* Step 1: parent 0 (clk26m) */
	ops->mmio_wr(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_CLR_OFF, VCP_MMUP_MUX_MASK);
	ops->mmio_wr(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_UPD0_OFF, VCP_MMUP_UPD_BIT);
	cfg = ops->mmio_rd(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_OFF);
	if (((cfg & VCP_MMUP_MUX_MASK) >> VCP_MMUP_MUX_SHIFT) != VCP_MMUP_PARENT_26M) {
		return VCP_ERR_NOT_READY;
	}
	/* Step 2: parent 5 (mainpll_d3) */
	ops->mmio_wr(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_CLR_OFF, VCP_MMUP_MUX_MASK);
	ops->mmio_wr(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_SET_OFF,
	    VCP_MMUP_PARENT_MAINPLL_D3 << VCP_MMUP_MUX_SHIFT);
	ops->mmio_wr(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_UPD0_OFF, VCP_MMUP_UPD_BIT);
	cfg = ops->mmio_rd(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_OFF);
	ctx->last_topckgen_cfg2 = cfg;
	if (((cfg & VCP_MMUP_MUX_MASK) >> VCP_MMUP_MUX_SHIFT) != VCP_MMUP_PARENT_MAINPLL_D3) {
		return VCP_ERR_NOT_READY;
	}
	ctx->mmup_clk_switches++;
	return VCP_OK;
}

static int
vcp_p1a_map_all_regions(struct vcp_p1a_ctx *ctx)
{
	const struct vcp_hw_ops *ops = &ctx->ops;

	/* Sol R17-5 #2: Query hyp mode (0xbb00ffa4) FIRST before writing ANY PTE or bank0 reg! */
	uint64_t r0 = 0, r1 = 0;
	int64_t sret = ops->smc(ops->ctx, VCP_SMC_IOMMU_HYP_QUERY, 0, 0, 0, &r0, &r1);
	ctx->last_hyp_r0 = r0;
	ctx->last_smc_fid = VCP_SMC_IOMMU_HYP_QUERY;
	ctx->last_smc_r0 = r0;
	ctx->last_smc_r1 = r1;
	if (sret != 0 || r0 != 0ull) {
		return (r0 == 1ull) ? VCP_ERR_HYP_UNSUPPORTED : VCP_ERR_SMC;
	}

	/* Verify caller supplied real 35-bit physical backing for all 8 regions */
	for (uint32_t i = 0; i < VCP_SHARE_REGION_COUNT; i++) {
		struct vcp_share_region *r = &ctx->regions[i];
		if (r->mapped_bytes == 0u || (r->mapped_bytes & (VCP_PAGE_4K - 1u)) != 0u) {
			return VCP_ERR_BAD_ARG;
		}
		uint32_t pages = r->mapped_bytes / VCP_PAGE_4K;
		for (uint32_t p = 0; p < pages; p++) {
			uint64_t pa = r->page_pas != NULL ? r->page_pas[p]
			    : (r->data_pa + (uint64_t)p * VCP_PAGE_4K);
			int rc = vcp_pt_map_4k(&ctx->pool, r->iova + (uint64_t)p * VCP_PAGE_4K,
			    pa, false, ops);
			if (rc != VCP_OK) {
				return rc;
			}
		}
		r->mapped = true;
	}
	/* Ensure zeroed IVRP scratch and full PGD are clean to PoC */
	ops->dcache_clean(ops->ctx, ctx->pool.scratch_va, ctx->pool.scratch_bytes);
	ops->dcache_clean(ops->ctx, ctx->pool.pgd_va, VCP_PGD_BYTES);

	/* Save original bank0 registers before taking ownership */
	ctx->saved_mdp.pt_base = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE);
	ctx->saved_mdp.misc = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_MISC_CTRL);
	ctx->saved_mdp.dcm_dis = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_DCM_DIS);
	ctx->saved_mdp.ctrl = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CTRL);
	ctx->saved_mdp.ivrp = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_IVRP_PADDR);
	ctx->saved_mdp.int_ctrl0 = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_CONTROL0);
	ctx->saved_mdp.int_main = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_MAIN_CONTROL);
	ctx->saved_mdp.valid = true;

	uint32_t pt_reg = 0u, ivrp_reg = 0u;
	int rc = vcp_encode_pt_base(ctx->pool.pgd_pa, &pt_reg);
	if (rc != VCP_OK) return rc;
	rc = vcp_encode_ivrp_paddr(ctx->pool.scratch_pa, &ivrp_reg);
	if (rc != VCP_OK) return rc;

	/* Program MDP IOMMU normal bank0 per Sol R17-4 §4.1 (keep IRQ masked in polling P1a) */
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_CONTROL0, 0u);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_MAIN_CONTROL, 0u);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_MISC_CTRL,
	    ctx->saved_mdp.misc & 0xfff5fff5u);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_DCM_DIS, 0u);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CTRL,
	    ctx->saved_mdp.ctrl | 0xau);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_IVRP_PADDR, ivrp_reg);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE, pt_reg);
	(void)ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE);
	ctx->bank0_owned = true;

	/*
	 * Sol R17-5 #3: Domain 7 secure map sync (0xbb00ffa2, x1=0x50000000, x2=1, x3=0x304000).
	 * On non-zero return, do NOT auto-invoke bank4 init (0xc2000514); return error & rollback cleanly.
	 */
	if (vcp_call_smc(ctx, VCP_SMC_IOMMU_SEC_MAP,
	    (uint32_t)ctx->min_iova, (uint32_t)(ctx->min_iova >> 32),
	    (uint32_t)ctx->mapped_span, &r0, &r1) != VCP_OK) {
		return VCP_ERR_SMC;
	}
	ctx->sec_mapped = true;

	rc = vcp_mdp_tlbi_range(ops, ctx->min_iova, ctx->mapped_span, 1000u);
	if (rc != VCP_OK) {
		return rc;
	}
	ctx->state = VCP_ST_MAPPED_IOVA;
	return VCP_OK;
}

static int
vcp_p1a_unmap_and_restore_mdp(struct vcp_p1a_ctx *ctx)
{
	const struct vcp_hw_ops *ops = &ctx->ops;
	int first_err = VCP_OK;

	/* 1. Clear all 8-region L2 PTEs & PoC clean */
	for (uint32_t i = 0; i < VCP_SHARE_REGION_COUNT; i++) {
		struct vcp_share_region *r = &ctx->regions[i];
		if (!r->mapped) continue;
		uint32_t pages = r->mapped_bytes / VCP_PAGE_4K;
		for (uint32_t p = 0; p < pages; p++) {
			(void)vcp_pt_unmap_4k(&ctx->pool, r->iova + (uint64_t)p * VCP_PAGE_4K, ops);
		}
		r->mapped = false;
	}
	/* 2. Secure unmap (0xbb00ffa3) + range TLBI over true mapped span */
	if (ctx->sec_mapped) {
		uint64_t r0 = 0, r1 = 0;
		if (vcp_call_smc(ctx, VCP_SMC_IOMMU_SEC_UNMAP,
		    (uint32_t)ctx->min_iova, (uint32_t)(ctx->min_iova >> 32),
		    (uint32_t)ctx->mapped_span, &r0, &r1) != VCP_OK) {
			if (first_err == VCP_OK) first_err = VCP_ERR_SMC;
		} else {
			ctx->sec_mapped = false;
		}
	}
	if (ctx->bank0_owned) {
		int rc = vcp_mdp_tlbi_range(ops, ctx->min_iova, ctx->mapped_span, 1000u);
		if (rc != VCP_OK && first_err == VCP_OK) {
			first_err = rc;
		}
	}
	/* 3. Retire L1 pointers -> PoC clean -> restore saved bank0 regs -> TLBI all */
	if (ctx->pool.l2_used > 0u) {
		for (uint32_t i = 0; i < ctx->pool.l2_used; i++) {
			uint32_t l1_idx = ctx->pool.l2_l1_index[i];
			ctx->pool.pgd_va[l1_idx] = 0u;
		}
		ops->dcache_clean(ops->ctx, ctx->pool.pgd_va, VCP_PGD_BYTES);
		ctx->pool.l2_used = 0u;
	}

	if (ctx->bank0_owned && ctx->saved_mdp.valid) {
		ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE, ctx->saved_mdp.pt_base);
		ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_IVRP_PADDR, ctx->saved_mdp.ivrp);
		ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_DCM_DIS, ctx->saved_mdp.dcm_dis);
		ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_MISC_CTRL, ctx->saved_mdp.misc);
		ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_CONTROL0, ctx->saved_mdp.int_ctrl0);
		ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_MAIN_CONTROL, ctx->saved_mdp.int_main);
		int rc = vcp_mdp_tlbi_all(ops, 1000u);
		if (rc != VCP_OK && first_err == VCP_OK) {
			first_err = rc;
		}
		ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CTRL, ctx->saved_mdp.ctrl);
		(void)ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE);
		if (first_err == VCP_OK) {
			ctx->bank0_owned = false;
		}
	}
	return first_err;
}

int
vcp_p1a_run_iommu_selftest(struct vcp_p1a_ctx *ctx)
{
	if (ctx == NULL) return VCP_ERR_BAD_ARG;
	if (ctx->state == VCP_ST_QUARANTINED) return VCP_ERR_QUARANTINED;

	int rc = vcp_p1a_check_ro_guards(ctx);
	if (rc != VCP_OK) {
		ctx->last_error = rc;
		return rc;
	}
	rc = vcp_p1a_map_all_regions(ctx);
	int unmap_rc = vcp_p1a_unmap_and_restore_mdp(ctx);
	if (unmap_rc != VCP_OK) {
		ctx->state = VCP_ST_QUARANTINED;
		ctx->last_error = unmap_rc;
		return unmap_rc;
	}
	if (rc != VCP_OK) {
		ctx->state = VCP_ST_OFF;
		ctx->last_error = rc;
		return rc;
	}
	ctx->state = VCP_ST_RESTORED;
	ctx->last_error = VCP_OK;
	return VCP_OK;
}

static int
vcp_hyp_fail_quarantine(struct vcp_p1a_ctx *ctx, int err)
{
	ctx->el2_pending = false;
	ctx->el2_dirty = true;
	ctx->cold_reset_only = true;
	ctx->state = VCP_ST_QUARANTINED;
	ctx->last_error = err;
	return err;
}

static int
vcp_hyp_prepare_live(struct vcp_p1a_ctx *ctx, bool single_page,
    bool do_bank_init, bool do_irq_off,
    uint64_t *out_start, uint64_t *out_span,
    uint32_t *out_start_pack, uint32_t *out_end_pack)
{
	if (ctx == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (ctx->state == VCP_ST_QUARANTINED) {
		return VCP_ERR_QUARANTINED;
	}
	if (ctx->state != VCP_ST_OFF && ctx->state != VCP_ST_SNAPSHOT_RO &&
	    ctx->state != VCP_ST_HYP_RESTORED_COLD) {
		ctx->last_error = VCP_ERR_NOT_READY;
		return VCP_ERR_NOT_READY;
	}
	const struct vcp_hw_ops *ops = &ctx->ops;
	if (ops->mmio_rd == NULL || ops->mmio_wr == NULL ||
	    (ops->smc == NULL && ops->smc4 == NULL) ||
	    ops->dcache_clean == NULL || ops->udelay == NULL || ops->now_us == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (ctx->pool.pgd_va == NULL || ctx->pool.l2_base_va == NULL ||
	    ctx->pool.scratch_va == NULL || ctx->pool.l2_used != 0u) {
		ctx->last_error = VCP_ERR_BAD_ARG;
		return VCP_ERR_BAD_ARG;
	}

	/* Pre-validate all 6 type=1 rule encodings before ANY hardware/SMC side effect */
	uint32_t rule_pfn[VCP_HYP_RULE_COUNT];
	uint32_t rule_pages[VCP_HYP_RULE_COUNT];
	for (uint32_t i = 0u; i < VCP_HYP_RULE_COUNT; i++) {
		int vrc = vcp_encode_hyp_rule(kVcpHypRules[i].base, kVcpHypRules[i].size,
		    &rule_pfn[i], &rule_pages[i]);
		if (vrc != VCP_OK) {
			ctx->last_error = vrc;
			return vrc;
		}
	}

	/* Compute & pre-validate exact ffa7 PACK_PAGE range before ANY EL2 SMC */
	uint64_t map_start = VCP_DOM7_IOVA_BASE;
	uint64_t map_span = single_page ? (uint64_t)VCP_PAGE_4K : ctx->mapped_span;
	if (map_span == 0ull || (map_span & (VCP_PAGE_4K - 1ull)) != 0ull ||
	    map_start > VCP_DOM7_IOVA_END - map_span) {
		ctx->last_error = VCP_ERR_BAD_ARG;
		return VCP_ERR_BAD_ARG;
	}
	uint32_t start_pack = 0u, end_pack = 0u;
	int rc = vcp_encode_tlbi_va(map_start, &start_pack);
	if (rc != VCP_OK) {
		ctx->last_error = rc;
		return rc;
	}
	rc = vcp_encode_tlbi_va(map_start + map_span - 1ull, &end_pack);
	if (rc != VCP_OK) {
		ctx->last_error = rc;
		return rc;
	}

	uint32_t pt_reg = 0u, ivrp_reg = 0u;
	rc = vcp_encode_pt_base(ctx->pool.pgd_pa, &pt_reg);
	if (rc != VCP_OK) {
		ctx->last_error = rc;
		return rc;
	}
	rc = vcp_encode_ivrp_paddr(ctx->pool.scratch_pa, &ivrp_reg);
	if (rc != VCP_OK) {
		ctx->last_error = rc;
		return rc;
	}

	/*
	 * Step 1: Re-sample PD / bclk / bank0 guard.
	 * On initial hyp attach PT_BASE must be 0; after a prior cold-reset hyp run in
	 * the same boot, GenieZone EL2 may keep its shadow PGD (0x7d000000..0x7f1fffff)
	 * sticky in hardware PT_BASE even after AP writes 0 — allow that ONLY when
	 * ctx->state == VCP_ST_HYP_RESTORED_COLD && ctx->hyp_rules_registered.
	 */
	rc = vcp_p1a_snapshot_ro(ctx);
	if (rc != VCP_OK) {
		return rc;
	}
	bool pt_is_el2_shadow = (ctx->last_mdp_pt_base >= VCP_HYP_PROTPGD_BASE &&
	    ctx->last_mdp_pt_base < VCP_HYP_PROTPGD_END &&
	    (ctx->last_mdp_pt_base & 0x7fu) == 0u);
	if (ctx->last_mdp_pt_base != 0u &&
	    !(ctx->state == VCP_ST_HYP_RESTORED_COLD && ctx->hyp_rules_registered && pt_is_el2_shadow)) {
		ctx->last_error = VCP_ERR_NOT_READY;
		return VCP_ERR_NOT_READY;
	}
	ctx->hyp_step = VCP_HYP_STEP_RO_OK;

	/* Step 2: Independent 0xbb00ffa4 query; require exact r0 == 1 (never downgrade) */
	struct vcp_smc_res qres = { 0, 0, 0, 0 };
	(void)vcp_invoke_smc4(ctx, VCP_SMC_IOMMU_HYP_QUERY, 0ull, 0ull, 0ull, &qres);
	ctx->last_hyp_r0 = qres.r0;
	if (qres.r0 != 1ull) {
		ctx->last_error = (qres.r0 == 0ull) ? VCP_ERR_HYP_UNSUPPORTED : VCP_ERR_SMC;
		return ctx->last_error;
	}
	ctx->hyp_mode = true;
	ctx->hyp_step = VCP_HYP_STEP_QUERY_OK;
	ctx->hyp_last_start_pack = start_pack;
	ctx->hyp_last_end_pack = end_pack;
	memset(&ctx->ffa7_map_res, 0, sizeof(ctx->ffa7_map_res));
	memset(&ctx->ffa7_unmap_res, 0, sizeof(ctx->ffa7_unmap_res));

	/*
	 * Step 3: Record pending + latch COLD_RESET_ONLY BEFORE the first EL2-mutating SMC!
	 * From this point onward vcp_p1a_quiesce_for_return() unconditionally returns false,
	 * blocking both manual hakid RETURN and the 600s auto-RETURN timer (Sol R17-6/R17-7).
	 */
	ctx->cold_reset_only = true;
	if (!ctx->hyp_rules_registered) {
		memset(ctx->ffa5_res, 0, sizeof(ctx->ffa5_res));
		ctx->hyp_rules_ok_mask = 0u;
		ctx->el2_pending = true;
		ctx->hyp_step = VCP_HYP_STEP_FFA5_PENDING;
		for (uint32_t i = 0u; i < VCP_HYP_RULE_COUNT; i++) {
			struct vcp_smc_res r = { 0, 0, 0, 0 };
			(void)vcp_invoke_smc4(ctx, VCP_SMC_IOMMU_HYP_RULE,
			    (uint64_t)rule_pfn[i], (uint64_t)rule_pages[i], VCP_HYP_PLAT_ID, &r);
			ctx->ffa5_res[i] = r;
			ctx->el2_dirty = true;
			if (r.r0 != 0ull) {
				return vcp_hyp_fail_quarantine(ctx, VCP_ERR_SMC);
			}
			ctx->hyp_rules_ok_mask |= (1u << i);
		}
		ctx->el2_pending = false;
		ctx->hyp_rules_registered = true;
	}
	ctx->hyp_step = VCP_HYP_STEP_FFA5_OK;

	/*
	 * Optional explicit Variant B bank1..4 INIT (Sol R17-9 §2 & §2.1):
	 *   - 0xc2000514(0x10400): installs BL31 protect root in MDP bank1 & secure root in bank4
	 *     (also turns on bank1..4 internal IRQ bits & overwrites single-slot backup).
	 *   - 0xc2000514(0x10401, x2=0): disables bank1..4 internal IRQ bits so polling prototype
	 *     cannot cause an interrupt storm regardless of GIC group/enable state.
	 *   - NEVER auto-invoked on error; only called when caller explicitly selects Variant B.
	 */
	if (do_bank_init) {
		memset(&ctx->bank_init_res, 0, sizeof(ctx->bank_init_res));
		memset(&ctx->bank_irq_off_res, 0, sizeof(ctx->bank_irq_off_res));
		ctx->el2_pending = true;
		ctx->hyp_step = VCP_HYP_STEP_BANK_INIT_PENDING;
		(void)vcp_invoke_smc4(ctx, VCP_SMC_IOMMU_SEC_CTRL,
		    VCP_SEC_IOMMU_MDP_INIT, 0ull, 0ull, &ctx->bank_init_res);
		ctx->el2_pending = false;
		ctx->el2_dirty = true;
		ctx->p1a2_used_bank_init = true;
		if (ctx->bank_init_res.r0 != 0ull) {
			return vcp_hyp_fail_quarantine(ctx, VCP_ERR_SMC);
		}
		ctx->hyp_step = VCP_HYP_STEP_BANK_INIT_OK;
		if (do_irq_off) {
			ctx->el2_pending = true;
			(void)vcp_invoke_smc4(ctx, VCP_SMC_IOMMU_SEC_CTRL,
			    VCP_SEC_IOMMU_MDP_IRQ_EN, 0ull, 0ull, &ctx->bank_irq_off_res);
			ctx->el2_pending = false;
			ctx->p1a2_used_irq_off = true;
			if (ctx->bank_irq_off_res.r0 != 0ull) {
				return vcp_hyp_fail_quarantine(ctx, VCP_ERR_SMC);
			}
			ctx->hyp_step = VCP_HYP_STEP_BANK_IRQ_OFF_OK;
		}
	}

	/*
	 * Step 4: Clean empty PGD + IVRP scratch to PoC, save bank0, program controlled bank0
	 * (keep INT0=0 / INT_MAIN=0 masked; do NOT touch bank1..4 or WR_LEN_CTRL or DISP IOMMU).
	 * Matches stock attach order: ffa5 -> empty PGD -> hw_init -> PT_BASE -> map -> ffa7 -> TLBI.
	 */
	ops->dcache_clean(ops->ctx, ctx->pool.scratch_va, ctx->pool.scratch_bytes);
	ops->dcache_clean(ops->ctx, ctx->pool.pgd_va, VCP_PGD_BYTES);

	ctx->saved_mdp.pt_base = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE);
	ctx->saved_mdp.misc = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_MISC_CTRL);
	ctx->saved_mdp.dcm_dis = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_DCM_DIS);
	ctx->saved_mdp.ctrl = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CTRL);
	ctx->saved_mdp.ivrp = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_IVRP_PADDR);
	ctx->saved_mdp.int_ctrl0 = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_CONTROL0);
	ctx->saved_mdp.int_main = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_MAIN_CONTROL);
	ctx->saved_mdp.valid = true;

	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_CONTROL0, 0u);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_MAIN_CONTROL, 0u);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_MISC_CTRL,
	    ctx->saved_mdp.misc & 0xfff5fff5u);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_DCM_DIS, 0u);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CTRL,
	    ctx->saved_mdp.ctrl | 0xau);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_IVRP_PADDR, ivrp_reg);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE, pt_reg);
	uint32_t rb = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE);
	ctx->pt_base_readback = rb;
	ctx->bank0_owned = true;
	/*
	 * boot-1160 silicon proof: GenieZone EL2 Stage-2 traps AP writes to 0x1e810000
	 * (PT_BASE = 0x90200000) and substitutes its own shadow PGD (0x7d100000) inside
	 * mblock-14-platform_mtksmmu_protpgd [0x7d000000, 0x7f200000). Accept exact
	 * pt_reg OR aligned shadow PGD inside that DT-verified reserved window; reject
	 * anything else (incl. 0 or out-of-range values).
	 */
	bool rb_is_shadow = (rb >= VCP_HYP_PROTPGD_BASE && rb < VCP_HYP_PROTPGD_END &&
	    (rb & 0x7fu) == 0u);
	if (rb != pt_reg && !rb_is_shadow) {
		return vcp_hyp_fail_quarantine(ctx, VCP_ERR_NOT_READY);
	}
	ctx->hyp_step = VCP_HYP_STEP_BANK0_OK;

	/* Step 5: Populate 4 KiB PTE(s) (L2 + PoC clean before L1 + PoC clean) */
	if (single_page) {
		struct vcp_share_region *r0 = &ctx->regions[0];
		uint64_t pa0 = (r0->page_pas != NULL) ? r0->page_pas[0] : r0->data_pa;
		rc = vcp_pt_map_4k(&ctx->pool, map_start, pa0, false, ops);
		if (rc != VCP_OK) {
			return vcp_hyp_fail_quarantine(ctx, rc);
		}
	} else {
		for (uint32_t i = 0u; i < VCP_SHARE_REGION_COUNT; i++) {
			struct vcp_share_region *r = &ctx->regions[i];
			if (r->mapped_bytes == 0u || (r->mapped_bytes & (VCP_PAGE_4K - 1ull)) != 0u) {
				return vcp_hyp_fail_quarantine(ctx, VCP_ERR_BAD_ARG);
			}
			uint32_t pages = r->mapped_bytes / VCP_PAGE_4K;
			for (uint32_t p = 0u; p < pages; p++) {
				uint64_t pa = (r->page_pas != NULL) ? r->page_pas[p]
				    : (r->data_pa + (uint64_t)p * VCP_PAGE_4K);
				rc = vcp_pt_map_4k(&ctx->pool, r->iova + (uint64_t)p * VCP_PAGE_4K,
				    pa, false, ops);
				if (rc != VCP_OK) {
					return vcp_hyp_fail_quarantine(ctx, rc);
				}
			}
			r->mapped = true;
		}
	}
	ops->dcache_clean(ops->ctx, ctx->pool.pgd_va, VCP_PGD_BYTES);
	ctx->hyp_step = VCP_HYP_STEP_PT_MAPPED;

	/* Step 6: Hyp map sync SMC 0xbb00ffa7(PACK(start), PACK(end_inc), table_id=0) */
	ctx->el2_pending = true;
	ctx->hyp_step = VCP_HYP_STEP_FFA7_MAP_PENDING;
	(void)vcp_invoke_smc4(ctx, VCP_SMC_IOMMU_HYP_SYNC,
	    (uint64_t)start_pack, (uint64_t)end_pack, VCP_HYP_TABLE_ID, &ctx->ffa7_map_res);
	ctx->el2_pending = false;
	ctx->el2_dirty = true;
	if (ctx->ffa7_map_res.r0 != 0ull) {
		/* Sol R17-6 §5: NEVER ignore non-zero ffa7 and continue like stock */
		return vcp_hyp_fail_quarantine(ctx, VCP_ERR_SMC);
	}
	ctx->sec_mapped = true;
	ctx->hyp_step = VCP_HYP_STEP_FFA7_MAP_OK;

	/* Step 7: Local AP MDP range TLBI + CPE completion (required after ffa7 per R17-6 §2) */
	rc = vcp_mdp_tlbi_range(ops, map_start, map_span, 1000u);
	if (rc != VCP_OK) {
		return vcp_hyp_fail_quarantine(ctx, rc);
	}
	ctx->state = VCP_ST_MAPPED_IOVA;
	ctx->hyp_step = VCP_HYP_STEP_TLBI_MAP_OK;
	*out_start = map_start;
	*out_span = map_span;
	*out_start_pack = start_pack;
	*out_end_pack = end_pack;
	return VCP_OK;
}

static int
vcp_hyp_cleanup_live(struct vcp_p1a_ctx *ctx, bool single_page,
    uint64_t map_start, uint64_t map_span, uint32_t start_pack, uint32_t end_pack)
{
	const struct vcp_hw_ops *ops = &ctx->ops;
	int rc;

	/* Step 8: clear PTE(s) + PoC clean */
	if (single_page) {
		rc = vcp_pt_unmap_4k(&ctx->pool, map_start, ops);
		if (rc != VCP_OK) {
			return vcp_hyp_fail_quarantine(ctx, rc);
		}
	} else {
		for (uint32_t i = 0u; i < VCP_SHARE_REGION_COUNT; i++) {
			struct vcp_share_region *r = &ctx->regions[i];
			if (!r->mapped) continue;
			uint32_t pages = r->mapped_bytes / VCP_PAGE_4K;
			for (uint32_t p = 0u; p < pages; p++) {
				rc = vcp_pt_unmap_4k(&ctx->pool,
				    r->iova + (uint64_t)p * VCP_PAGE_4K, ops);
				if (rc != VCP_OK) {
					return vcp_hyp_fail_quarantine(ctx, rc);
				}
			}
			r->mapped = false;
		}
	}
	ctx->hyp_step = VCP_HYP_STEP_PT_CLEARED;

	/* Step 9: Hyp unmap sync — EXACT SAME SMC 0xbb00ffa7 with identical arguments (no ffa3!) */
	ctx->el2_pending = true;
	ctx->hyp_step = VCP_HYP_STEP_FFA7_UNMAP_PENDING;
	(void)vcp_invoke_smc4(ctx, VCP_SMC_IOMMU_HYP_SYNC,
	    (uint64_t)start_pack, (uint64_t)end_pack, VCP_HYP_TABLE_ID, &ctx->ffa7_unmap_res);
	ctx->el2_pending = false;
	if (ctx->ffa7_unmap_res.r0 != 0ull) {
		return vcp_hyp_fail_quarantine(ctx, VCP_ERR_SMC);
	}
	ctx->sec_mapped = false;
	ctx->hyp_step = VCP_HYP_STEP_FFA7_UNMAP_OK;

	/* Step 10: Local AP MDP range TLBI + CPE */
	rc = vcp_mdp_tlbi_range(ops, map_start, map_span, 1000u);
	if (rc != VCP_OK) {
		return vcp_hyp_fail_quarantine(ctx, rc);
	}
	ctx->hyp_step = VCP_HYP_STEP_TLBI_UNMAP_OK;

	/* Step 11: Retire L1 pointer(s) -> PoC clean -> restore PT_BASE -> all-TLBI -> restore CTRL */
	for (uint32_t i = 0u; i < ctx->pool.l2_used; i++) {
		uint32_t l1_idx = ctx->pool.l2_l1_index[i];
		ctx->pool.pgd_va[l1_idx] = 0u;
	}
	ops->dcache_clean(ops->ctx, ctx->pool.pgd_va, VCP_PGD_BYTES);
	ctx->pool.l2_used = 0u;

	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE, 0u);
	uint32_t pt_rest = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE);
	ctx->pt_rest_readback = pt_rest;
	ctx->last_mdp_pt_base = pt_rest;
	/*
	 * Note: on hyp shadow-PGD hardware, writing 0 to PT_BASE may either clear to 0
	 * or remain pinned at EL2's shadow PGD (rb). Record exact pt_rest_readback and
	 * reject only unexpected values outside {0, saved_mdp.pt_base, pt_base_readback}.
	 */
	if (pt_rest != 0u && pt_rest != ctx->saved_mdp.pt_base &&
	    pt_rest != ctx->pt_base_readback) {
		return vcp_hyp_fail_quarantine(ctx, VCP_ERR_NOT_READY);
	}
	rc = vcp_mdp_tlbi_all(ops, 1000u);
	if (rc != VCP_OK) {
		return vcp_hyp_fail_quarantine(ctx, rc);
	}
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_IVRP_PADDR, ctx->saved_mdp.ivrp);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_DCM_DIS, ctx->saved_mdp.dcm_dis);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_MISC_CTRL, ctx->saved_mdp.misc);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_CONTROL0, 0u);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_MAIN_CONTROL, 0u);
	ops->mmio_wr(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CTRL, ctx->saved_mdp.ctrl);
	ctx->last_mdp_pt_base = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE);
	ctx->bank0_owned = false;

	/*
	 * AP bank0 is cleanly restored, but GenieZone EL2 rules (and potential EL2 refs)
	 * have no proven inverse: keep cold_reset_only=true and retain pool/backing!
	 */
	ctx->hyp_step = VCP_HYP_STEP_BANK0_RESTORED;
	ctx->state = VCP_ST_HYP_RESTORED_COLD;
	ctx->last_error = VCP_OK;
	return VCP_OK;
}

int
vcp_p1a_run_hyp_iommu_cold(struct vcp_p1a_ctx *ctx, bool single_page)
{
	uint64_t map_start = 0ull, map_span = 0ull;
	uint32_t start_pack = 0u, end_pack = 0u;
	int rc = vcp_hyp_prepare_live(ctx, single_page, false, false,
	    &map_start, &map_span, &start_pack, &end_pack);
	if (rc != VCP_OK) {
		return rc;
	}
	return vcp_hyp_cleanup_live(ctx, single_page, map_start, map_span, start_pack, end_pack);
}

static void
vcp_sample_logger_ro(const struct vcp_hw_ops *ops, uint32_t mbox3_st,
    bool *out_valid, uint32_t out_words[VCP_MBOX3_LOGGER_WORDS])
{
	/* Sol R17-10 §1/§2 #5: strictly RO 6-word copy of chan18 slot24; NEVER W1C bit12! */
	if ((mbox3_st & VCP_MBOX3_LOGGER_MASK) == 0u) {
		return;
	}
	for (uint32_t i = 0u; i < VCP_MBOX3_LOGGER_WORDS; i++) {
		out_words[i] = ops->mmio_rd(ops->ctx,
		    VCP_MBOX3_BASE + VCP_MBOX3_LOGGER_DATA_OFF + (uint64_t)i * 4ull);
	}
	*out_valid = true;
}

static void
vcp_sample_hart_snap(const struct vcp_hw_ops *ops, uint64_t elapsed_us,
    struct vcp_hart_snap *s)
{
	/* Sol R17-10 §2 #2-3: strictly RO single reads under DAPC/clock guard (no writes) */
	s->t_us = (elapsed_us > 0xffffffffull) ? 0xffffffffu : (uint32_t)elapsed_us;
	s->gipc_pend = ops->mmio_rd(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_GIPC4_CLR_OFF);
	s->gpr0 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_REBOOT_GPR_OFF);
	s->gpr1 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_REBOOT_GPR1_OFF);
	s->sync = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_BOOT_SYNC_OFF);
	s->status = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_STATUS_OFF);
	s->pc0 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_PC_OFF);
	s->h1pc = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_H1PC_OFF);
	s->mbox1_st = ops->mmio_rd(ops->ctx, VCP_MBOX1_BASE + VCP_MBOX1_CLR_OFF);
	s->mbox3_st = ops->mmio_rd(ops->ctx, VCP_MBOX3_BASE + VCP_MBOX3_CLR_OFF);
	s->valid = true;
}

static void
vcp_capture_ro_diag(struct vcp_p1a_ctx *ctx)
{
	/*
	 * Sol R17-9 §4 & R17-10 §2: STRICTLY read-only single reads!
	 * NEVER call 0xc2000514 TF_DUMP op5 (modifies INT_CONTROL0 |= 0x1000!),
	 * NEVER touch DUMP_START, NON_SEC_CON, bank1..4 MMIO, or DISP IOMMU 0x1e802000.
	 */
	const struct vcp_hw_ops *ops = &ctx->ops;
	struct vcp_ro_diag *d = &ctx->ro_diag;
	memset(d, 0, sizeof(*d));
	d->spm_e6c = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
	d->spm_e70 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_MM_PROC_OFF);
	d->spm_f34 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_F34_OFF);
	d->spm_f38 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_F38_OFF);
	d->mminfra_cg0 = ops->mmio_rd(ops->ctx, VCP_MMINFRA_CFG_BASE + VCP_MMINFRA_CG0_STA_OFF);
	d->topckgen_cfg2 = ops->mmio_rd(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG2_OFF);
	if (ctx->dapc_enabled && vcp_spm_mminfra_is_on(d->spm_e6c) &&
	    vcp_spm_mmproc_is_awake_sram_on(d->spm_e70) && vcp_bclk_is_on(d->mminfra_cg0)) {
		d->cfg_gipc_pend = ops->mmio_rd(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_GIPC4_CLR_OFF);
		d->core_r00 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_RSTN_CLR_OFF);
		d->core_r04 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_RSTN_SET_OFF);
		d->core_r44 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF);
		d->core_r48 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF);
		d->core_r54 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_REBOOT_GPR_OFF);
		d->core_r58 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_REBOOT_GPR1_OFF);
		d->core_r5c = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_BOOT_SYNC_OFF);
		d->core_r70 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_STATUS_OFF);
		d->pc0 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_PC_OFF);
		d->lr0 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_LR_OFF);
		d->sp0 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_SP_OFF);
		d->h1pc0 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_H1PC_OFF);
		ops->udelay(ops->ctx, 1000u);
		d->pc1 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_PC_OFF);
		d->lr1 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_LR_OFF);
		d->sp1 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_SP_OFF);
		d->h1pc1 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_H1PC_OFF);
		d->mbox1_st = ops->mmio_rd(ops->ctx, VCP_MBOX1_BASE + VCP_MBOX1_CLR_OFF);
		d->mbox1_data = ops->mmio_rd(ops->ctx, VCP_MBOX1_BASE + VCP_MBOX1_READY0_DATA_OFF);
		d->mbox3_st = ops->mmio_rd(ops->ctx, VCP_MBOX3_BASE + VCP_MBOX3_CLR_OFF);
		d->mbox3_data = ops->mmio_rd(ops->ctx, VCP_MBOX3_BASE + VCP_MBOX3_READY1_DATA_OFF);
		vcp_sample_logger_ro(ops, d->mbox3_st, &d->logger_valid, d->logger_words);
	}
	if (vcp_spm_mminfra_is_on(d->spm_e6c) && vcp_bclk_is_on(d->mminfra_cg0)) {
		d->mmu_pt = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_PT_BASE);
		d->mmu_ctrl = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_CTRL);
		d->mmu_int0 = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_CONTROL0);
		d->mmu_intm = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_MAIN_CONTROL);
		d->mmu_fst0 = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_FAULT_ST0);
		d->mmu_fst1 = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_FAULT_ST1);
		d->mmu_fva0 = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_FAULT_VA0);
		d->mmu_fva1 = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_FAULT_VA1);
		d->mmu_ipa0 = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INVLD_PA0);
		d->mmu_ipa1 = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INVLD_PA1);
		d->mmu_fid0 = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_ID0);
		d->mmu_fid1 = ops->mmio_rd(ops->ctx, VCP_MDP_IOMMU_BASE + MDP_MMU_INT_ID1);
	}
	d->valid = true;
}

static int
vcp_poll_ready_strict(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms)
{
	/*
	 * Sol R17-9 §3 #11-13 & §5: read & verify payload of EVERY arrived READY source
	 * independently BEFORE writing 0x1ec24094=1 and W1C-ing ONLY verified READY bit(s).
	 */
	const struct vcp_hw_ops *ops = &ctx->ops;
	uint64_t start_us = ops->now_us(ops->ctx);
	uint64_t deadline_us = start_us + (uint64_t)ready_timeout_ms * 1000ull;
	ctx->ready_source_mask = 0u;
	ctx->ready_payload = 0u;
	ctx->ready0_payload = 0u;
	ctx->ready1_payload = 0u;
	ctx->ready_elapsed_us = 0u;

	for (;;) {
		uint32_t s1 = ops->mmio_rd(ops->ctx, VCP_MBOX1_BASE + VCP_MBOX1_CLR_OFF);
		uint32_t s3 = ops->mmio_rd(ops->ctx, VCP_MBOX3_BASE + VCP_MBOX3_CLR_OFF);
		bool got0 = (s1 & VCP_MBOX1_READY0_MASK) != 0u;
		bool got1 = (s3 & VCP_MBOX3_READY1_MASK) != 0u;
		if (got0 || got1) {
			uint32_t pay0 = got0
			    ? ops->mmio_rd(ops->ctx, VCP_MBOX1_BASE + VCP_MBOX1_READY0_DATA_OFF) : 0u;
			uint32_t pay1 = got1
			    ? ops->mmio_rd(ops->ctx, VCP_MBOX3_BASE + VCP_MBOX3_READY1_DATA_OFF) : 0u;
			bool ok0 = !got0 || (pay0 == VCP_EXPECTED_SRAM_SIZE);
			bool ok1 = !got1 || (pay1 == VCP_EXPECTED_SRAM_SIZE);
			ctx->ready_source_mask = (got0 ? 1u : 0u) | (got1 ? 2u : 0u);
			ctx->ready0_payload = pay0;
			ctx->ready1_payload = pay1;
			ctx->ready_payload = got0 ? pay0 : pay1;
			uint64_t elapsed = ops->now_us(ops->ctx) - start_us;
			ctx->ready_elapsed_us = (elapsed > 0xffffffffull) ? 0xffffffffu : (uint32_t)elapsed;

			/* Ack SPM + W1C ONLY verified READY bits (never swallow bad payload!) */
			if ((got0 && ok0) || (got1 && ok1)) {
				ops->mmio_wr(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_CLR_SPM_OFF, 1u);
				if (got0 && ok0) {
					ops->mmio_wr(ops->ctx, VCP_MBOX1_BASE + VCP_MBOX1_CLR_OFF,
					    VCP_MBOX1_READY0_MASK);
				}
				if (got1 && ok1) {
					ops->mmio_wr(ops->ctx, VCP_MBOX3_BASE + VCP_MBOX3_CLR_OFF,
					    VCP_MBOX3_READY1_MASK);
				}
			}
			if (!ok0 || !ok1) {
				return VCP_ERR_BAD_PAYLOAD;
			}
			return VCP_OK;
		}
		if (ops->now_us(ops->ctx) >= deadline_us) {
			uint64_t elapsed = ops->now_us(ops->ctx) - start_us;
			ctx->ready_elapsed_us = (elapsed > 0xffffffffull) ? 0xffffffffu : (uint32_t)elapsed;
			return VCP_ERR_READY_TIMEOUT;
		}
		ops->udelay(ops->ctx, 500u);
	}
}

int
vcp_p1b_resolve_shm0_offset(uint64_t mem0_iova, uint32_t mem0_bytes,
    uint32_t shared_addr, uint32_t want_bytes, uint32_t *out_offset)
{
	if (out_offset == NULL || want_bytes == 0u || mem0_bytes == 0u || shared_addr == 0u) {
		return VCP_ERR_RANGE;
	}
	if (want_bytes > mem0_bytes) {
		return VCP_ERR_RANGE;
	}
	/*
	 * mtk-vcodec-dec-v2.ko 0x6d28..0x6d30 subtracts low 28 bits of reserve_mem0 IOVA
	 * without bounds checks. Reject both underflow and full-length overflow strictly.
	 */
	uint32_t base_lo28 = (uint32_t)(mem0_iova & 0x0fffffffu);
	uint32_t ret_lo28 = shared_addr & 0x0fffffffu;
	if (ret_lo28 < base_lo28) {
		return VCP_ERR_RANGE;
	}
	uint32_t off = ret_lo28 - base_lo28;
	if (off > mem0_bytes - want_bytes) {
		return VCP_ERR_RANGE;
	}
	*out_offset = off;
	return VCP_OK;
}

static int
vcp_mbox0_send_words(const struct vcp_hw_ops *ops, const uint32_t *words,
    uint32_t word_count, uint32_t busy_timeout_us)
{
	if (word_count == 0u || word_count > VCP_MBOX0_MAX_WORDS) {
		return VCP_ERR_BAD_ARG;
	}
	uint64_t t0 = ops->now_us(ops->ctx);
	for (;;) {
		if ((ops->mmio_rd(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_SET_OFF) &
		    VCP_MBOX0_TX_VDEC_MASK) == 0u) {
			break;
		}
		if (ops->now_us(ops->ctx) - t0 >= busy_timeout_us) {
			return VCP_ERR_IPI_TIMEOUT;
		}
		ops->udelay(ops->ctx, 50u);
	}
	for (uint32_t i = 0u; i < word_count; i++) {
		ops->mmio_wr(ops->ctx,
		    VCP_MBOX0_BASE + VCP_MBOX0_TX_DATA_OFF + (uint64_t)i * 4ull,
		    words[i]);
	}
	/* Non-RMW trigger write (Sol R17-10 §3); mmio_wr embeds full barrier */
	ops->mmio_wr(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_SET_OFF, VCP_MBOX0_TX_VDEC_MASK);
	return VCP_OK;
}

static uint64_t
vcp_u64_from_le_words(uint32_t lo, uint32_t hi)
{
	return (uint64_t)lo | ((uint64_t)hi << 32);
}

static uint32_t
vcp_count_nonzero_entries(const uint8_t *buf, uint32_t count, uint32_t stride)
{
	uint32_t nz = 0u;
	for (uint32_t i = 0u; i < count; i++) {
		const uint8_t *p = buf + (size_t)i * (size_t)stride;
		bool any = false;
		for (uint32_t j = 0u; j < stride; j++) {
			if (p[j] != 0u) {
				any = true;
				break;
			}
		}
		if (any) {
			nz++;
		}
	}
	return nz;
}

int
vcp_p1b_query_cap_on_live(struct vcp_p1a_ctx *ctx, uint32_t query_id,
    uint32_t timeout_ms, bool allow_c005_type6,
    const void *shm0_va, uint32_t shm0_bytes,
    void *out_buf, uint32_t out_cap)
{
	if (ctx == NULL || shm0_va == NULL || out_buf == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	uint32_t want_bytes = 0u;
	uint32_t entry_stride = 0u;
	if (query_id == VCP_VDEC_QUERY_ID_8) {
		want_bytes = VCP_QCAP_QUERY8_BYTES;
		entry_stride = VCP_QCAP_QUERY8_STRIDE;
	} else if (query_id == VCP_VDEC_QUERY_ID_9) {
		want_bytes = VCP_QCAP_QUERY9_BYTES;
		entry_stride = VCP_QCAP_QUERY9_STRIDE;
	} else {
		return VCP_ERR_BAD_ARG;
	}
	if (out_cap < want_bytes) {
		return VCP_ERR_BAD_ARG;
	}
	if (ctx->state != VCP_ST_READY || !ctx->dapc_enabled || !ctx->reset_released ||
	    !ctx->regions[0].mapped || shm0_bytes < ctx->regions[0].payload_bytes) {
		return VCP_ERR_NOT_READY;
	}
	if (timeout_ms == 0u || timeout_ms > 5000u) {
		timeout_ms = 2000u;
	}

	const struct vcp_hw_ops *ops = &ctx->ops;
	struct vcp_p1b_qcap_res *qr = &ctx->qcap;
	memset(qr, 0, sizeof(*qr));
	memset(out_buf, 0, want_bytes);
	qr->attempted = true;
	qr->allow_c005_type6 = allow_c005_type6;
	qr->query_id = query_id;
	uint32_t ctx_id = (query_id == VCP_VDEC_QUERY_ID_8) ? 0x108u : 0x109u;
	qr->ctx_id = ctx_id;

	uint64_t ctrl_cookie = 0x484b5643544c0000ull | (uint64_t)ctx_id;
	uint64_t out_cookie = 0x484b564f55540000ull | ((uint64_t)query_id << 8) | (uint64_t)ctx_id;

	/* Refuse if mbox0 RX1 already holds a stale unowned message (Sol R17-10 §3) */
	if ((ops->mmio_rd(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF) &
	    VCP_MBOX0_RX_VDEC_MASK) != 0u) {
		qr->rc = VCP_ERR_STALE_MBOX;
		return qr->rc;
	}

	/* Build exact 40B (10-word) A006 packet: 8B wire header + 32B payload */
	uint32_t tx[10];
	memset(tx, 0, sizeof(tx));
	tx[0] = VCP_VDEC_LOGICAL_ID;
	tx[1] = 0x20u; /* payload_len = 32B -> words = (32 + 11) >> 2 = 10 */
	tx[2] = VCP_VDEC_MSG_QUERY_CAP;
	tx[3] = ctx_id;
	tx[4] = query_id;
	tx[5] = 0u;
	tx[6] = (uint32_t)(ctrl_cookie & 0xffffffffull);
	tx[7] = (uint32_t)(ctrl_cookie >> 32);
	tx[8] = (uint32_t)(out_cookie & 0xffffffffull);
	tx[9] = (uint32_t)(out_cookie >> 32);

	uint64_t t0 = ops->now_us(ops->ctx);
	int src = vcp_mbox0_send_words(ops, tx, 10u, 100000u);
	if (src != VCP_OK) {
		qr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
		qr->rc = src;
		return src;
	}

	uint64_t deadline = t0 + (uint64_t)timeout_ms * 1000ull;
	for (;;) {
		uint32_t rx_st = ops->mmio_rd(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF);
		if ((rx_st & VCP_MBOX0_RX_VDEC_MASK) != 0u) {
			uint32_t rx[VCP_MBOX0_MAX_WORDS];
			for (uint32_t i = 0u; i < VCP_MBOX0_MAX_WORDS; i++) {
				rx[i] = ops->mmio_rd(ops->ctx,
				    VCP_MBOX0_BASE + VCP_MBOX0_RX_DATA_OFF + (uint64_t)i * 4ull);
			}
			memcpy(qr->last_rx_words, rx, sizeof(rx));
			qr->rx_count++;
			qr->last_logical_id = rx[0];
			qr->last_payload_len = rx[1];
			uint32_t msg_id = rx[2];

			/* Basic wire envelope validation; NEVER W1C unhandled/malformed frames */
			if (rx[0] != VCP_VDEC_LOGICAL_ID || rx[1] < 12u || rx[1] > 0x40u) {
				qr->unexpected_msg_id = msg_id;
				qr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				qr->rc = VCP_ERR_BAD_PAYLOAD;
				return qr->rc;
			}

			if (msg_id == VCP_VDEC_MSG_MEM_ALLOC) {
				uint32_t mem_type = (rx[1] >= 0x1cu) ? rx[8] : 0xffffffffu;
				if (!allow_c005_type6 || rx[1] < 0x1cu ||
				    mem_type != VCP_VDEC_MEM_TYPE_SHM0 ||
				    qr->c005_count >= VCP_P1B_MAX_C005_REPLIES ||
				    !ctx->regions[3].mapped || !ctx->regions[5].mapped) {
					qr->unexpected_msg_id = msg_id;
					qr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
					qr->rc = VCP_ERR_UNEXPECTED_CB;
					return qr->rc;
				}
				uint32_t pack_m3 = 0u, pack_m5 = 0u;
				if (vcp_pack_iova(ctx->regions[3].iova, &pack_m3) != VCP_OK ||
				    vcp_pack_iova(ctx->regions[5].iova, &pack_m5) != VCP_OK) {
					qr->unexpected_msg_id = msg_id;
					qr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
					qr->rc = VCP_ERR_RANGE;
					return qr->rc;
				}
				qr->c005_count++;
				qr->c005_last_ctx = rx[3];
				qr->c005_last_cookie = vcp_u64_from_le_words(rx[6], rx[7]);

				/* Ack owned RX1 bit ONLY after copying & validating C005/type6 */
				ops->mmio_wr(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_CLR_SPM_OFF, 1u);
				ops->mmio_wr(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF,
				    VCP_MBOX0_RX_VDEC_MASK);

				/* Reply exact 72B (18-word) D005 per dec.ko 0x6698..0x6704 & 0x71e0..0x7214 */
				uint32_t d5[VCP_MBOX0_MAX_WORDS];
				memset(d5, 0, sizeof(d5));
				d5[0] = VCP_VDEC_LOGICAL_ID;
				d5[1] = 0x40u;
				d5[2] = VCP_VDEC_MSG_MEM_ACK;
				d5[3] = rx[3];
				d5[4] = 0u; /* status = 0 */
				d5[5] = 0u;
				d5[6] = rx[6];
				d5[7] = rx[7];
				d5[8] = VCP_VDEC_MEM_TYPE_SHM0;
				d5[9] = ctx->regions[0].payload_bytes;
				d5[10] = (uint32_t)(ctx->regions[0].iova & 0xffffffffull);
				d5[11] = (uint32_t)(ctx->regions[0].iova >> 32);
				d5[12] = d5[10];
				d5[13] = d5[11];
				d5[14] = (uint32_t)(VCP_P1B_SHM0_VA_COOKIE & 0xffffffffull);
				d5[15] = (uint32_t)(VCP_P1B_SHM0_VA_COOKIE >> 32);
				d5[16] = pack_m3;
				d5[17] = pack_m5;
				int drc = vcp_mbox0_send_words(ops, d5, VCP_MBOX0_MAX_WORDS, 100000u);
				if (drc != VCP_OK) {
					qr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
					qr->rc = drc;
					return drc;
				}
				continue;
			}

			if (msg_id != VCP_VDEC_MSG_QUERY_ACK) {
				/* C001/C003/other unimplemented callbacks: NEVER forge ACK! */
				qr->unexpected_msg_id = msg_id;
				qr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				qr->rc = VCP_ERR_UNEXPECTED_CB;
				return qr->rc;
			}

			/* Validate B006 length, ctx_id, status, cookies, query_id before touching shm0 */
			if (rx[1] < 0x2cu) {
				qr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				qr->rc = VCP_ERR_BAD_PAYLOAD;
				return qr->rc;
			}
			uint64_t got_ctrl = vcp_u64_from_le_words(rx[6], rx[7]);
			uint64_t got_out = vcp_u64_from_le_words(rx[10], rx[11]);
			qr->ack_status = (int32_t)rx[4];
			qr->ack_query_id = rx[8];
			qr->shared_addr = rx[12];
			/*
			 * Stock mtk-vcodec-dec-v2.ko (0x6d08) does NOT check rx[3]: live MT6895
			 * VCP firmware (boot-1169) fills rx[3] with its own vcu_inst_addr inside
			 * reserve_mem0 (0xc006da00) instead of echoing A006 ctx_id. Authenticate
			 * strictly via both 64-bit sentinel cookies (ctrl_cookie, out_cookie) + query_id.
			 */
			if (got_ctrl != ctrl_cookie || got_out != out_cookie || rx[8] != query_id) {
				qr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				qr->rc = VCP_ERR_BAD_PAYLOAD;
				return qr->rc;
			}

			/* Owned & authenticated B006: post-cb + W1C ONLY bit9 (0x200) */
			ops->mmio_wr(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_CLR_SPM_OFF, 1u);
			ops->mmio_wr(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF,
			    VCP_MBOX0_RX_VDEC_MASK);

			if (qr->ack_status != 0) {
				qr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				qr->rc = VCP_ERR_IPI_STATUS;
				return qr->rc;
			}

			uint32_t off = 0u;
			int orc = vcp_p1b_resolve_shm0_offset(ctx->regions[0].iova,
			    ctx->regions[0].payload_bytes, qr->shared_addr, want_bytes, &off);
			if (orc != VCP_OK) {
				qr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				qr->rc = orc;
				return orc;
			}
			qr->shm_offset = off;

			const uint8_t *src_ptr = (const uint8_t *)shm0_va + off;
			if (ops->dcache_inval != NULL) {
				ops->dcache_inval(ops->ctx, (void *)(uintptr_t)src_ptr, want_bytes);
			} else if (ops->dcache_clean != NULL) {
				ops->dcache_clean(ops->ctx, (void *)(uintptr_t)src_ptr, want_bytes);
			}
			memcpy(out_buf, src_ptr, want_bytes);
			qr->copied_bytes = want_bytes;
			qr->nonzero_entries = vcp_count_nonzero_entries((const uint8_t *)out_buf,
			    VCP_QCAP_ENTRY_COUNT, entry_stride);
			memcpy(qr->preview, out_buf, sizeof(qr->preview));
			uint64_t el = ops->now_us(ops->ctx) - t0;
			qr->elapsed_us = (el > 0xffffffffull) ? 0xffffffffu : (uint32_t)el;
			qr->ok = true;
			qr->rc = VCP_OK;
			return VCP_OK;
		}
		uint64_t now = ops->now_us(ops->ctx);
		if (now >= deadline) {
			uint64_t el = now - t0;
			qr->elapsed_us = (el > 0xffffffffull) ? 0xffffffffu : (uint32_t)el;
			qr->rc = VCP_ERR_IPI_TIMEOUT;
			return qr->rc;
		}
		ops->udelay(ops->ctx, 250u);
	}
}

static int
vcp_send_d005_type6(struct vcp_p1a_ctx *ctx, const uint32_t rx[VCP_MBOX0_MAX_WORDS],
    uint32_t pack_m3, uint32_t pack_m5)
{
	const struct vcp_hw_ops *ops = &ctx->ops;
	/* Ack owned RX1 bit ONLY after copying & validating C005/type6 */
	ops->mmio_wr(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_CLR_SPM_OFF, 1u);
	ops->mmio_wr(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF, VCP_MBOX0_RX_VDEC_MASK);

	/* Reply exact 72B (18-word) D005 per dec.ko 0x6698..0x6704 & 0x71e0..0x7214 */
	uint32_t d5[VCP_MBOX0_MAX_WORDS];
	memset(d5, 0, sizeof(d5));
	d5[0] = VCP_VDEC_LOGICAL_ID;
	d5[1] = 0x40u;
	d5[2] = VCP_VDEC_MSG_MEM_ACK;
	d5[3] = rx[3];
	d5[4] = 0u; /* status = 0 */
	d5[5] = 0u;
	d5[6] = rx[6];
	d5[7] = rx[7];
	d5[8] = VCP_VDEC_MEM_TYPE_SHM0;
	d5[9] = ctx->regions[0].payload_bytes;
	d5[10] = (uint32_t)(ctx->regions[0].iova & 0xffffffffull);
	d5[11] = (uint32_t)(ctx->regions[0].iova >> 32);
	d5[12] = d5[10];
	d5[13] = d5[11];
	d5[14] = (uint32_t)(VCP_P1B_SHM0_VA_COOKIE & 0xffffffffull);
	d5[15] = (uint32_t)(VCP_P1B_SHM0_VA_COOKIE >> 32);
	d5[16] = pack_m3;
	d5[17] = pack_m5;
	return vcp_mbox0_send_words(ops, d5, VCP_MBOX0_MAX_WORDS, 100000u);
}

static int
vcp_handle_c005_type0_d8(struct vcp_p1a_ctx *ctx, struct vcp_p2a_init_res *pr,
    const uint32_t rx[VCP_MBOX0_MAX_WORDS], const uint64_t *d8_page_pas, uint32_t d8_page_count)
{
	const struct vcp_hw_ops *ops = &ctx->ops;
	if (d8_page_pas == NULL || d8_page_count == 0u || rx[1] < 0x20u) {
		return VCP_ERR_UNEXPECTED_CB;
	}
	uint32_t req_bytes = rx[9];
	if (req_bytes == 0u || req_bytes > d8_page_count * VCP_PAGE_4K ||
	    pr->c005_t0_count >= VCP_P2A_MAX_D8_SLOTS) {
		return VCP_ERR_RANGE;
	}
	uint32_t n_pages = (req_bytes + VCP_PAGE_4K - 1u) / VCP_PAGE_4K;
	if (n_pages == 0u || pr->d8_pages_used + n_pages > d8_page_count) {
		return VCP_ERR_NOMEM;
	}
	uint64_t iova = VCP_DOM8_IOVA_BASE + (uint64_t)pr->d8_pages_used * VCP_PAGE_4K;
	uint64_t map_bytes = (uint64_t)n_pages * VCP_PAGE_4K;
	/* Sol R17-11 §4: type0/3 MUST NOT cross a 256 MiB boundary (including exact end) */
	if (iova < VCP_DOM8_IOVA_BASE || iova + map_bytes > VCP_DOM8_IOVA_END ||
	    ((iova ^ (iova + (uint64_t)req_bytes)) >> 28) != 0ull ||
	    ((iova ^ (iova + map_bytes - 1ull)) >> 28) != 0ull) {
		return VCP_ERR_RANGE;
	}
	for (uint32_t p = 0u; p < n_pages; p++) {
		int mrc = vcp_pt_map_4k_in_aperture(&ctx->pool, iova + (uint64_t)p * VCP_PAGE_4K,
		    d8_page_pas[pr->d8_pages_used + p], false,
		    VCP_DOM8_IOVA_BASE, VCP_DOM8_IOVA_END, ops);
		if (mrc != VCP_OK) {
			return mrc;
		}
	}
	uint32_t sp = 0u, ep = 0u;
	if (vcp_pack_iova(iova, &sp) != VCP_OK ||
	    vcp_pack_iova(iova + (uint64_t)(n_pages - 1u) * VCP_PAGE_4K, &ep) != VCP_OK) {
		return VCP_ERR_RANGE;
	}
	struct vcp_smc_res sr = { 0, 0, 0, 0 };
	(void)vcp_invoke_smc4(ctx, VCP_SMC_IOMMU_HYP_SYNC, (uint64_t)sp, (uint64_t)ep,
	    VCP_HYP_TABLE_ID, &sr);
	if (sr.r0 != 0ull) {
		return VCP_ERR_SMC;
	}
	int trc = vcp_mdp_tlbi_range(ops, iova, map_bytes, 100000u);
	if (trc != VCP_OK) {
		return trc;
	}
	uint32_t slot = pr->c005_t0_count++;
	uint64_t cookie = VCP_P2A_D8_VA_COOKIE_BASE + (uint64_t)slot;
	pr->d8_pages_used += n_pages;
	pr->d8_slot_iova[slot] = iova;
	pr->d8_slot_bytes[slot] = req_bytes;
	pr->d8_slot_cookie[slot] = cookie;
	pr->d8_slot_active[slot] = true;

	ops->mmio_wr(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_CLR_SPM_OFF, 1u);
	ops->mmio_wr(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF, VCP_MBOX0_RX_VDEC_MASK);

	uint32_t d5[VCP_MBOX0_MAX_WORDS];
	memset(d5, 0, sizeof(d5));
	d5[0] = VCP_VDEC_LOGICAL_ID;
	d5[1] = 0x40u;
	d5[2] = VCP_VDEC_MSG_MEM_ACK;
	d5[3] = rx[3];
	d5[4] = 0u;
	d5[5] = 0u;
	d5[6] = rx[6];
	d5[7] = rx[7];
	d5[8] = VCP_VDEC_MEM_TYPE_WORK;
	d5[9] = req_bytes;
	d5[10] = (uint32_t)(iova & 0xffffffffull);
	d5[11] = (uint32_t)(iova >> 32);
	d5[12] = d5[10]; /* common 0x2f30: PA field stores DMA IOVA copy */
	d5[13] = d5[11];
	d5[14] = (uint32_t)(cookie & 0xffffffffull);
	d5[15] = (uint32_t)(cookie >> 32);
	return vcp_mbox0_send_words(ops, d5, VCP_MBOX0_MAX_WORDS, 100000u);
}

static int
vcp_handle_c006_d8_free(struct vcp_p1a_ctx *ctx, struct vcp_p2a_init_res *pr,
    const uint32_t rx[VCP_MBOX0_MAX_WORDS])
{
	const struct vcp_hw_ops *ops = &ctx->ops;
	if (rx[1] < 0x38u) {
		return VCP_ERR_BAD_PAYLOAD;
	}
	uint64_t got_iova = vcp_u64_from_le_words(rx[10], rx[11]);
	uint64_t got_cookie = vcp_u64_from_le_words(rx[14], rx[15]);
	int matched = -1;
	for (uint32_t i = 0u; i < pr->c005_t0_count; i++) {
		if (pr->d8_slot_active[i] &&
		    (pr->d8_slot_cookie[i] == got_cookie || pr->d8_slot_iova[i] == got_iova)) {
			matched = (int)i;
			break;
		}
	}
	if (matched < 0) {
		return VCP_ERR_BAD_PAYLOAD;
	}
	/* Logical free ONLY — retain mapped PTEs & backing pages until physical cold reset! */
	pr->d8_slot_active[matched] = false;
	pr->c006_count++;
	ops->mmio_wr(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_CLR_SPM_OFF, 1u);
	ops->mmio_wr(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF, VCP_MBOX0_RX_VDEC_MASK);

	uint32_t d6[VCP_MBOX0_MAX_WORDS];
	for (uint32_t i = 0u; i < VCP_MBOX0_MAX_WORDS; i++) {
		d6[i] = rx[i];
	}
	d6[0] = VCP_VDEC_LOGICAL_ID;
	d6[1] = 0x40u;
	d6[2] = VCP_VDEC_MSG_MEM_FREE_ACK;
	d6[4] = 0u;
	return vcp_mbox0_send_words(ops, d6, VCP_MBOX0_MAX_WORDS, 100000u);
}

static int
vcp_p2a_wait_ack(struct vcp_p1a_ctx *ctx, struct vcp_p2a_init_res *pr,
    uint32_t want_msg_id, uint64_t ctrl_cookie, uint64_t t0, uint64_t deadline,
    const uint64_t *d8_page_pas, uint32_t d8_page_count,
    uint32_t out_rx[VCP_MBOX0_MAX_WORDS])
{
	const struct vcp_hw_ops *ops = &ctx->ops;
	for (;;) {
		uint32_t rx_st = ops->mmio_rd(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF);
		if ((rx_st & VCP_MBOX0_RX_VDEC_MASK) != 0u) {
			uint32_t rx[VCP_MBOX0_MAX_WORDS];
			for (uint32_t i = 0u; i < VCP_MBOX0_MAX_WORDS; i++) {
				rx[i] = ops->mmio_rd(ops->ctx,
				    VCP_MBOX0_BASE + VCP_MBOX0_RX_DATA_OFF + i * 4ull);
				pr->last_rx_words[i] = rx[i];
			}
			pr->rx_count++;
			uint32_t msg_id = rx[2];
			if (rx[0] != VCP_VDEC_LOGICAL_ID || rx[1] < 12u || rx[1] > 0x40u) {
				pr->unexpected_msg_id = msg_id;
				pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				pr->rc = VCP_ERR_BAD_PAYLOAD;
				return pr->rc;
			}
			if (msg_id == VCP_VDEC_MSG_MEM_ALLOC) {
				uint32_t mem_type = (rx[1] >= 0x1cu) ? rx[8] : 0xffffffffu;
				if (rx[1] >= 0x1cu && mem_type == VCP_VDEC_MEM_TYPE_SHM0) {
					uint32_t pack_m3 = 0u, pack_m5 = 0u;
					if (pr->c005_count >= VCP_P1B_MAX_C005_REPLIES ||
					    !ctx->regions[3].mapped || !ctx->regions[5].mapped ||
					    vcp_pack_iova(ctx->regions[3].iova, &pack_m3) != VCP_OK ||
					    vcp_pack_iova(ctx->regions[5].iova, &pack_m5) != VCP_OK) {
						pr->unexpected_msg_id = msg_id;
						pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
						pr->rc = VCP_ERR_UNEXPECTED_CB;
						return pr->rc;
					}
					pr->c005_count++;
					int drc = vcp_send_d005_type6(ctx, rx, pack_m3, pack_m5);
					if (drc != VCP_OK) {
						pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
						pr->rc = drc;
						return drc;
					}
					continue;
				}
				if (rx[1] >= 0x20u && mem_type == VCP_VDEC_MEM_TYPE_WORK &&
				    vcp_u64_from_le_words(rx[6], rx[7]) == ctrl_cookie) {
					int drc = vcp_handle_c005_type0_d8(ctx, pr, rx,
					    d8_page_pas, d8_page_count);
					if (drc != VCP_OK) {
						pr->unexpected_msg_id = msg_id;
						pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
						pr->rc = drc;
						return drc;
					}
					continue;
				}
				/* type 1..5 (incl. DISP UBE_LAT type 2/5): refuse fail-closed! */
				pr->unexpected_msg_id = msg_id;
				pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				pr->rc = VCP_ERR_UNEXPECTED_CB;
				return pr->rc;
			}
			if (msg_id == VCP_VDEC_MSG_MEM_FREE) {
				int frc = vcp_handle_c006_d8_free(ctx, pr, rx);
				if (frc != VCP_OK) {
					pr->unexpected_msg_id = msg_id;
					pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
					pr->rc = frc;
					return frc;
				}
				continue;
			}
			if (msg_id != want_msg_id) {
				/* C001..C004 / C007 / unknown: NEVER forge ACK or W1C! */
				pr->unexpected_msg_id = msg_id;
				pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				pr->rc = VCP_ERR_UNEXPECTED_CB;
				return pr->rc;
			}
			if (rx[1] >= 0x18u && vcp_u64_from_le_words(rx[6], rx[7]) != ctrl_cookie) {
				pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				pr->rc = VCP_ERR_BAD_PAYLOAD;
				return pr->rc;
			}
			ops->mmio_wr(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_CLR_SPM_OFF, 1u);
			ops->mmio_wr(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF,
			    VCP_MBOX0_RX_VDEC_MASK);
			memcpy(out_rx, rx, sizeof(rx));
			return VCP_OK;
		}
		if (ops->now_us(ops->ctx) >= deadline) {
			pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
			pr->rc = VCP_ERR_IPI_TIMEOUT;
			return pr->rc;
		}
		ops->udelay(ops->ctx, 250u);
	}
}

static int
vcp_p2a_lifecycle_on_live(struct vcp_p1a_ctx *ctx, uint32_t timeout_ms,
    void *shm0_va, uint32_t shm0_bytes,
    const uint64_t *d8_page_pas, uint32_t d8_page_count,
    bool do_sps_parse, uint64_t bs_pa, uint32_t bs_bytes)
{
	if (ctx == NULL || shm0_va == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (do_sps_parse && (bs_pa == 0ull || bs_bytes == 0u || bs_bytes > VCP_PAGE_4K)) {
		return VCP_ERR_BAD_ARG;
	}
	if (ctx->state != VCP_ST_READY || !ctx->dapc_enabled || !ctx->reset_released ||
	    !ctx->regions[0].mapped || shm0_bytes < ctx->regions[0].payload_bytes) {
		return VCP_ERR_NOT_READY;
	}
	if (timeout_ms == 0u || timeout_ms > 5000u) {
		timeout_ms = 2000u;
	}
	const struct vcp_hw_ops *ops = &ctx->ops;
	struct vcp_p2a_init_res *pr = &ctx->p2a;
	memset(pr, 0, sizeof(*pr));
	pr->attempted = true;
	pr->do_sps_parse = do_sps_parse;
	pr->bs_bytes = bs_bytes;
	const uint32_t ctx_id = 0x200u;
	const uint64_t ctrl_cookie = 0x484b56494e490200ull; /* "HKVINI\x02\x00" */
	pr->ctx_id = ctx_id;

	uint32_t stale = ops->mmio_rd(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF);
	if ((stale & VCP_MBOX0_RX_VDEC_MASK) != 0u) {
		pr->rc = VCP_ERR_STALE_MBOX;
		return pr->rc;
	}

	/* Stock dec.ko 0x870c..0x880c: A000 INIT (8B hdr + 24B payload = 8 words) */
	uint32_t tx[8];
	tx[0] = VCP_VDEC_LOGICAL_ID;
	tx[1] = 0x18u;
	tx[2] = VCP_VDEC_MSG_INIT;
	tx[3] = ctx_id;
	tx[4] = 0u;
	tx[5] = 0u;
	tx[6] = (uint32_t)(ctrl_cookie & 0xffffffffull);
	tx[7] = (uint32_t)(ctrl_cookie >> 32);

	uint64_t t0 = ops->now_us(ops->ctx);
	uint64_t deadline = t0 + (uint64_t)timeout_ms * 1000ull;
	int src = vcp_mbox0_send_words(ops, tx, 8u, 100000u);
	if (src != VCP_OK) {
		pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
		pr->rc = src;
		return src;
	}
	pr->stage = 1u;

	/* Phase 1: wait for B000 INIT_ACK (answering ONLY proven C005/t6, C009, C005/t0, C006) */
	for (;;) {
		uint32_t rx_st = ops->mmio_rd(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF);
		if ((rx_st & VCP_MBOX0_RX_VDEC_MASK) != 0u) {
			uint32_t rx[VCP_MBOX0_MAX_WORDS];
			for (uint32_t i = 0u; i < VCP_MBOX0_MAX_WORDS; i++) {
				rx[i] = ops->mmio_rd(ops->ctx,
				    VCP_MBOX0_BASE + VCP_MBOX0_RX_DATA_OFF + i * 4ull);
				pr->last_rx_words[i] = rx[i];
			}
			pr->rx_count++;
			uint32_t msg_id = rx[2];
			if (rx[0] != VCP_VDEC_LOGICAL_ID || rx[1] < 12u || rx[1] > 0x40u) {
				pr->unexpected_msg_id = msg_id;
				pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				pr->rc = VCP_ERR_BAD_PAYLOAD;
				return pr->rc;
			}
			if (msg_id == VCP_VDEC_MSG_MEM_ALLOC) {
				uint32_t mem_type = (rx[1] >= 0x1cu) ? rx[8] : 0xffffffffu;
				if (rx[1] >= 0x1cu && mem_type == VCP_VDEC_MEM_TYPE_SHM0) {
					uint32_t pack_m3 = 0u, pack_m5 = 0u;
					if (pr->c005_count >= VCP_P1B_MAX_C005_REPLIES ||
					    !ctx->regions[3].mapped || !ctx->regions[5].mapped ||
					    vcp_pack_iova(ctx->regions[3].iova, &pack_m3) != VCP_OK ||
					    vcp_pack_iova(ctx->regions[5].iova, &pack_m5) != VCP_OK) {
						pr->unexpected_msg_id = msg_id;
						pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
						pr->rc = VCP_ERR_UNEXPECTED_CB;
						return pr->rc;
					}
					pr->c005_count++;
					int drc = vcp_send_d005_type6(ctx, rx, pack_m3, pack_m5);
					if (drc != VCP_OK) {
						pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
						pr->rc = drc;
						return drc;
					}
					continue;
				}
				if (rx[1] >= 0x20u && mem_type == VCP_VDEC_MEM_TYPE_WORK &&
				    vcp_u64_from_le_words(rx[6], rx[7]) == ctrl_cookie) {
					int drc = vcp_handle_c005_type0_d8(ctx, pr, rx,
					    d8_page_pas, d8_page_count);
					if (drc != VCP_OK) {
						pr->unexpected_msg_id = msg_id;
						pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
						pr->rc = drc;
						return drc;
					}
					continue;
				}
				/* type 1..5 (incl. DISP UBE_LAT type 2/5): refuse fail-closed! */
				pr->unexpected_msg_id = msg_id;
				pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				pr->rc = VCP_ERR_UNEXPECTED_CB;
				return pr->rc;
			}
			if (msg_id == VCP_VDEC_MSG_MEM_FREE) {
				int frc = vcp_handle_c006_d8_free(ctx, pr, rx);
				if (frc != VCP_OK) {
					pr->unexpected_msg_id = msg_id;
					pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
					pr->rc = frc;
					return frc;
				}
				continue;
			}
			if (msg_id == VCP_VDEC_MSG_CHECK_CODEC) {
				if (rx[1] < 0x1cu || pr->c009_count >= VCP_P2A_MAX_C009_REPLIES ||
				    vcp_u64_from_le_words(rx[6], rx[7]) != ctrl_cookie) {
					pr->unexpected_msg_id = msg_id;
					pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
					pr->rc = VCP_ERR_BAD_PAYLOAD;
					return pr->rc;
				}
				pr->c009_count++;
				pr->c009_last_id = rx[8];
				if (rx[8] < 32u) {
					pr->c009_seen_mask |= (1u << rx[8]);
				}
				ops->mmio_wr(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_CLR_SPM_OFF, 1u);
				ops->mmio_wr(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF,
				    VCP_MBOX0_RX_VDEC_MASK);
				uint32_t d8[10];
				for (uint32_t di = 0u; di < 10u; di++) {
					d8[di] = rx[di];
				}
				d8[0] = VCP_VDEC_LOGICAL_ID;
				d8[1] = 0x20u;
				d8[2] = VCP_VDEC_MSG_CHECK_ACK;
				d8[3] = ctx_id;
				d8[4] = (rx[8] == VCP_VDEC_CODEC_H264 && rx[4] == 0u)
				    ? 0u : 0xffffffffu;
				int drc = vcp_mbox0_send_words(ops, d8, 10u, 100000u);
				if (drc != VCP_OK) {
					pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
					pr->rc = drc;
					return drc;
				}
				continue;
			}
			if (msg_id != VCP_VDEC_MSG_INIT_ACK) {
				pr->unexpected_msg_id = msg_id;
				pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				pr->rc = VCP_ERR_UNEXPECTED_CB;
				return pr->rc;
			}
			memcpy(pr->init_rx_words, rx, sizeof(rx));
			if (rx[1] < 0x1cu || vcp_u64_from_le_words(rx[6], rx[7]) != ctrl_cookie) {
				pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				pr->rc = VCP_ERR_BAD_PAYLOAD;
				return pr->rc;
			}
			pr->init_status = (int32_t)rx[4];
			pr->vsi_addr = rx[8];
			ops->mmio_wr(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_CLR_SPM_OFF, 1u);
			ops->mmio_wr(ops->ctx, VCP_MBOX0_BASE + VCP_MBOX0_CLR_OFF,
			    VCP_MBOX0_RX_VDEC_MASK);
			if (pr->init_status != 0) {
				pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				pr->rc = VCP_ERR_IPI_STATUS;
				return pr->rc;
			}
			uint32_t off = 0u;
			int orc = vcp_p1b_resolve_shm0_offset(ctx->regions[0].iova,
			    ctx->regions[0].payload_bytes, pr->vsi_addr, VCP_VDEC_VSI_BYTES, &off);
			if (orc != VCP_OK) {
				pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
				pr->rc = orc;
				return orc;
			}
			pr->vsi_offset = off;
			uint8_t *vsi = (uint8_t *)shm0_va + off;
			if (ops->dcache_inval != NULL) {
				ops->dcache_inval(ops->ctx, (void *)vsi, VCP_VDEC_VSI_BYTES);
			}
			memcpy(&pr->vsi_dpb, vsi + 0x1a30u, sizeof(uint32_t));
			memcpy(&pr->vsi_err_map, vsi + 0x1ae4u, sizeof(uint32_t));
			memcpy(&pr->vsi_fourcc, vsi + 0x1b30u, sizeof(uint32_t));
			pr->vsi_input_driven = (uint32_t)vsi[0x359cu]; /* u8 at +0x359c; +0x359d is separate byte */
			pr->init_ok = true;
			pr->stage = 2u;
			break;
		}
		if (ops->now_us(ops->ctx) >= deadline) {
			pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
			pr->rc = VCP_ERR_IPI_TIMEOUT;
			return pr->rc;
		}
		ops->udelay(ops->ctx, 250u);
	}

	/* Optional Phase 1b (Sol R17-12 §3/4): A005/type=1 + MDP d0 BS (ffa7, no ffa5) + A001 (FB=NULL) */
	if (do_sps_parse) {
		uint8_t *vsi = (uint8_t *)shm0_va + pr->vsi_offset;
		vsi[0x359du] = 0u; /* dec.ko 0x8818..0x8844 */
		ops->dcache_clean(ops->ctx, vsi, VCP_VDEC_VSI_BYTES);

		/* Stock dec.ko 0x10bc8..0x10be0 / 0x9578: A005 SET_PARAM type=1 (frame-size = 0,0), 64B */
		uint32_t sp[VCP_MBOX0_MAX_WORDS];
		memset(sp, 0, sizeof(sp));
		sp[0] = VCP_VDEC_LOGICAL_ID;
		sp[1] = 0x40u;
		sp[2] = VCP_VDEC_MSG_SET_PARAM;
		sp[3] = ctx_id;
		sp[4] = pr->vsi_addr;
		sp[5] = 1u; /* param_type = 1 (frame-size) */
		int rc5 = vcp_mbox0_send_words(ops, sp, VCP_MBOX0_MAX_WORDS, 100000u);
		if (rc5 != VCP_OK) {
			pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
			pr->rc = rc5;
			return rc5;
		}
		pr->stage = 21u;
		uint32_t b5[VCP_MBOX0_MAX_WORDS];
		rc5 = vcp_p2a_wait_ack(ctx, pr, VCP_VDEC_MSG_SET_PARAM_ACK, ctrl_cookie,
		    t0, deadline, d8_page_pas, d8_page_count, b5);
		if (rc5 != VCP_OK) {
			return rc5;
		}
		pr->a005_status = (int32_t)b5[4];
		if (pr->a005_status != 0) {
			pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
			pr->rc = VCP_ERR_IPI_STATUS;
			return pr->rc;
		}
		pr->a005_ok = true;
		pr->stage = 22u;

		/* Map 1x 4K BS page into MDP d0 @ 0x04000000 (outside d1..d8), ffa7 ONLY (no ffa5!) */
		int mrc = vcp_pt_map_4k_in_aperture(&ctx->pool, VCP_DOM0_BS_IOVA, bs_pa, false,
		    0x00001000ull, 0x20000000ull, ops);
		if (mrc != VCP_OK) {
			pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
			pr->rc = mrc;
			return mrc;
		}
		uint32_t bsp = 0u;
		if (vcp_pack_iova(VCP_DOM0_BS_IOVA, &bsp) != VCP_OK) {
			pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
			pr->rc = VCP_ERR_RANGE;
			return VCP_ERR_RANGE;
		}
		memset(&pr->d0_ffa7_res, 0, sizeof(pr->d0_ffa7_res));
		(void)vcp_invoke_smc4(ctx, VCP_SMC_IOMMU_HYP_SYNC, (uint64_t)bsp, (uint64_t)bsp,
		    VCP_HYP_TABLE_ID, &pr->d0_ffa7_res);
		if (pr->d0_ffa7_res.r0 != 0ull) {
			pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
			pr->rc = VCP_ERR_SMC;
			return VCP_ERR_SMC;
		}
		int trc = vcp_mdp_tlbi_range(ops, VCP_DOM0_BS_IOVA, VCP_PAGE_4K, 100000u);
		if (trc != VCP_OK) {
			pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
			pr->rc = trc;
			return trc;
		}
		pr->d0_mapped = true;
		pr->stage = 23u;

		/* Stock dec.ko 0x8988..0x8ab4: populate VSI BS fields & FB=NULL (no pixel DMA!) */
		uint64_t bs_iova = VCP_DOM0_BS_IOVA;
		uint64_t bs_ck = VCP_P2A_BS_COOKIE;
		uint64_t zero64 = 0ull;
		uint32_t zero32 = 0u;
		uint32_t no_fb_idx = 0xffu;
		memcpy(vsi + 0x1ac8u, &bs_ck, sizeof(uint64_t));
		memcpy(vsi + 0x1a38u, &bs_iova, sizeof(uint64_t));
		memcpy(vsi + 0x1ae8u, &zero64, sizeof(uint64_t));
		memcpy(vsi + 0x1af0u, &zero32, sizeof(uint32_t));
		if (pr->vsi_input_driven == 0u) {
			memcpy(vsi + 0x1ad0u, &zero64, sizeof(uint64_t));
			memcpy(vsi + 0x1adcu, &no_fb_idx, sizeof(uint32_t));
		}
		ops->dcache_clean(ops->ctx, vsi, VCP_VDEC_VSI_BYTES);

		/* Stock dec.ko 0x8ac0..0x8b04: A001 START (8B hdr + 28B payload = 9 words) */
		uint32_t s1[9];
		s1[0] = VCP_VDEC_LOGICAL_ID;
		s1[1] = 0x1cu;
		s1[2] = VCP_VDEC_MSG_START;
		s1[3] = ctx_id;
		s1[4] = pr->vsi_addr;
		s1[5] = VCP_PAGE_4K; /* BS alloc_len */
		s1[6] = bs_bytes;    /* BS bytesused */
		s1[7] = 0u;          /* flags */
		s1[8] = 0u;
		int rc1 = vcp_mbox0_send_words(ops, s1, 9u, 100000u);
		if (rc1 != VCP_OK) {
			pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
			pr->rc = rc1;
			return rc1;
		}
		pr->stage = 24u;
		uint32_t b1[VCP_MBOX0_MAX_WORDS];
		rc1 = vcp_p2a_wait_ack(ctx, pr, VCP_VDEC_MSG_START_ACK, ctrl_cookie,
		    t0, deadline, d8_page_pas, d8_page_count, b1);
		if (rc1 != VCP_OK) {
			return rc1;
		}
		pr->a001_status = (int32_t)b1[4];
		if (ops->dcache_inval != NULL) {
			ops->dcache_inval(ops->ctx, (void *)vsi, VCP_VDEC_VSI_BYTES);
		}
		memcpy(&pr->vsi_dpb, vsi + 0x1a30u, sizeof(uint32_t));
		memcpy(&pr->vsi_result, vsi + 0x1a34u, sizeof(uint32_t));
		memcpy(&pr->vsi_err_map, vsi + 0x1ae4u, sizeof(uint32_t));
		memcpy(&pr->vsi_pic_w, vsi + 0x1af8u, sizeof(uint32_t));
		memcpy(&pr->vsi_pic_h, vsi + 0x1afcu, sizeof(uint32_t));
		memcpy(&pr->vsi_buf_w, vsi + 0x1b00u, sizeof(uint32_t));
		memcpy(&pr->vsi_buf_h, vsi + 0x1b04u, sizeof(uint32_t));
		memcpy(&pr->vsi_y_sz, vsi + 0x1b08u, sizeof(uint32_t));
		memcpy(&pr->vsi_c_sz, vsi + 0x1b0cu, sizeof(uint32_t));
		memcpy(&pr->vsi_bitdepth, vsi + 0x1b28u, sizeof(uint32_t));
		memcpy(&pr->vsi_fourcc, vsi + 0x1b30u, sizeof(uint32_t));
		if (pr->a001_status != 0) {
			pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
			pr->rc = VCP_ERR_IPI_STATUS;
			return pr->rc;
		}
		pr->a001_ok = true;
		pr->stage = 25u;
	}

	/* Phase 2: stock dec.ko 0x9788..0x97b0: A003 DEINIT (8B hdr + 16B payload = 6 words) */
	uint32_t dtx[6];
	dtx[0] = VCP_VDEC_LOGICAL_ID;
	dtx[1] = 0x10u;
	dtx[2] = VCP_VDEC_MSG_DEINIT;
	dtx[3] = ctx_id;
	dtx[4] = pr->vsi_addr; /* vpu->inst_addr from B000 rx[8] (dec.ko 0x699c) */
	dtx[5] = 0u;
	int dsrc = vcp_mbox0_send_words(ops, dtx, 6u, 100000u);
	if (dsrc != VCP_OK) {
		pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
		pr->rc = dsrc;
		return dsrc;
	}
	pr->deinit_sent = true;
	pr->stage = 3u;

	uint32_t b3[VCP_MBOX0_MAX_WORDS];
	int drc = vcp_p2a_wait_ack(ctx, pr, VCP_VDEC_MSG_DEINIT_ACK, ctrl_cookie,
	    t0, deadline, d8_page_pas, d8_page_count, b3);
	if (drc != VCP_OK) {
		return drc;
	}
	pr->deinit_status = (int32_t)b3[4];
	pr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
	if (pr->deinit_status != 0) {
		pr->rc = VCP_ERR_IPI_STATUS;
		return pr->rc;
	}
	pr->deinit_ok = true;
	pr->stage = 4u;
	pr->rc = VCP_OK;
	return VCP_OK;
}

int
vcp_p2a_init_deinit_on_live(struct vcp_p1a_ctx *ctx, uint32_t timeout_ms,
    const void *shm0_va, uint32_t shm0_bytes,
    const uint64_t *d8_page_pas, uint32_t d8_page_count)
{
	return vcp_p2a_lifecycle_on_live(ctx, timeout_ms, (void *)(uintptr_t)shm0_va,
	    shm0_bytes, d8_page_pas, d8_page_count, false, 0ull, 0u);
}

static int
vcp_p1a_run_hyp_session_cold(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms,
    bool do_bank_init, bool do_irq_off, bool do_wsff,
    bool do_query, uint32_t query_id, uint32_t query_timeout_ms, bool allow_c005_type6,
    bool do_p2a_init, bool do_p2a_sps,
    void *shm0_va, uint32_t shm0_bytes,
    const uint64_t *d8_page_pas, uint32_t d8_page_count,
    uint64_t bs_pa, uint32_t bs_bytes,
    void *out_buf, uint32_t out_cap)
{
	if (ctx == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (ctx->state == VCP_ST_QUARANTINED) {
		return VCP_ERR_QUARANTINED;
	}
	/* Sol R17-9 §2: strict one-shot per cold boot (never retry variant B after A without cold reset!) */
	if (ctx->p1a2_attempted) {
		ctx->last_error = VCP_ERR_NOT_READY;
		return VCP_ERR_NOT_READY;
	}
	if (ready_timeout_ms == 0u || ready_timeout_ms > 5000u) {
		ready_timeout_ms = 4000u;
	}
	const struct vcp_hw_ops *ops = &ctx->ops;
	if (ops->mmio_rd == NULL || ops->mmio_wr == NULL ||
	    (ops->smc == NULL && ops->smc4 == NULL) ||
	    ops->dcache_clean == NULL || ops->udelay == NULL || ops->now_us == NULL) {
		return VCP_ERR_BAD_ARG;
	}

	/* Extra BL31 SPM f34 & f38 bit28 guard BEFORE any EL2/EL3 write (Sol R17-9 §3 #2) */
	ctx->last_spm_f34 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_F34_OFF);
	ctx->last_spm_f38 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_F38_OFF);
	if ((ctx->last_spm_f34 & VCP_SPM_F34_BIT28) == 0u ||
	    (ctx->last_spm_f38 & VCP_SPM_F34_BIT28) == 0u) {
		ctx->last_error = VCP_ERR_NOT_READY;
		return VCP_ERR_NOT_READY;
	}

	/* Prepare LIVE 8-region hyp mapping (keeps mapping active until confirmed halt!) */
	uint64_t map_start = 0ull, map_span = 0ull;
	uint32_t start_pack = 0u, end_pack = 0u;
	ctx->p1a2_used_bank_init = false;
	ctx->p1a2_used_irq_off = false;
	ctx->settle_converged = false;
	ctx->settle_elapsed_us = 0u;
	ctx->settle_samples = 0u;
	ctx->settle_logger_valid = false;
	ctx->halt_gpr_final = 0u;
	ctx->halt_gpr1_final = 0u;
	ctx->halt_status_final = 0u;
	memset(&ctx->settle_first, 0, sizeof(ctx->settle_first));
	memset(&ctx->settle_last, 0, sizeof(ctx->settle_last));
	memset(ctx->settle_logger_words, 0, sizeof(ctx->settle_logger_words));
	memset(ctx->halt_trace, 0, sizeof(ctx->halt_trace));
	memset(&ctx->ro_ext, 0, sizeof(ctx->ro_ext));
	memset(&ctx->qcap, 0, sizeof(ctx->qcap));
	memset(&ctx->ro_diag, 0, sizeof(ctx->ro_diag));
	int rc = vcp_hyp_prepare_live(ctx, false, do_bank_init, do_irq_off,
	    &map_start, &map_span, &start_pack, &end_pack);
	if (rc != VCP_OK) {
		if (ctx->el2_dirty || ctx->cold_reset_only) {
			ctx->p1a2_attempted = true;
		}
		return rc;
	}
	ctx->p1a2_attempted = true;

	/* DAPC_ON (0xc200052e, x1=1, x2=0) after PD/clock guards verified */
	memset(&ctx->dapc_on_res, 0, sizeof(ctx->dapc_on_res));
	ctx->el2_pending = true;
	(void)vcp_invoke_smc4(ctx, VCP_SMC_DAPC_CTRL, 1ull, 0ull, 0ull, &ctx->dapc_on_res);
	ctx->el2_pending = false;
	if (ctx->dapc_on_res.r0 != 0ull) {
		(void)vcp_hyp_cleanup_live(ctx, false, map_start, map_span, start_pack, end_pack);
		return vcp_hyp_fail_quarantine(ctx, VCP_ERR_SMC);
	}
	ctx->dapc_enabled = true;
	ctx->state = VCP_ST_DAPC_ON;
	ctx->hyp_step = VCP_HYP_STEP_DAPC_ON_OK;

	/* Snapshot original core0 shared regs + pre-RELEASE RO state + check stale READY bits */
	ctx->orig_core_iova = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF);
	ctx->orig_core_span = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF);
	ctx->ro_ext.pre_sync = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_BOOT_SYNC_OFF);
	ctx->ro_ext.pre_gpr0 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_REBOOT_GPR_OFF);
	ctx->ro_ext.pre_gpr1 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_REBOOT_GPR1_OFF);
	ctx->ro_ext.pre_st = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_STATUS_OFF);
	ctx->ro_ext.pre_pc0 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_PC_OFF);
	ctx->ro_ext.pre_pc0_latch = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_PC_LATCH_OFF);
	ctx->ro_ext.pre_tbuf = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_TBUF_WPTR_OFF);
	ctx->ro_ext.pre_valid = true;
	uint32_t m1_stale = ops->mmio_rd(ops->ctx, VCP_MBOX1_BASE + VCP_MBOX1_CLR_OFF);
	uint32_t m3_stale = ops->mmio_rd(ops->ctx, VCP_MBOX3_BASE + VCP_MBOX3_CLR_OFF);
	if ((m1_stale & VCP_MBOX1_READY0_MASK) != 0u ||
	    (m3_stale & VCP_MBOX3_READY1_MASK) != 0u) {
		vcp_capture_ro_diag(ctx);
		(void)vcp_invoke_smc4(ctx, VCP_SMC_DAPC_CTRL, 0ull, 0ull, 0ull, &ctx->dapc_off_res);
		ctx->dapc_enabled = false;
		(void)vcp_hyp_cleanup_live(ctx, false, map_start, map_span, start_pack, end_pack);
		return vcp_hyp_fail_quarantine(ctx, VCP_ERR_STALE_MBOX);
	}
	ctx->state = VCP_ST_OWNED_MAILBOX;

	/* Publish full 8-region PACK(minIOVA)=0x50000001 and span=0x304000, readback verify */
	ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF, ctx->packed_iova);
	ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF, (uint32_t)ctx->mapped_span);
	if (ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF) != ctx->packed_iova ||
	    ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF) != (uint32_t)ctx->mapped_span) {
		vcp_capture_ro_diag(ctx);
		ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF, ctx->orig_core_iova);
		ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF, ctx->orig_core_span);
		(void)vcp_invoke_smc4(ctx, VCP_SMC_DAPC_CTRL, 0ull, 0ull, 0ull, &ctx->dapc_off_res);
		ctx->dapc_enabled = false;
		(void)vcp_hyp_cleanup_live(ctx, false, map_start, map_span, start_pack, end_pack);
		return vcp_hyp_fail_quarantine(ctx, VCP_ERR_NOT_READY);
	}
	ctx->hyp_step = VCP_HYP_STEP_CORE_ARGS_OK;

	/* Stock single masked mmup_sel 0 -> 5 switch */
	rc = vcp_mmup_switch_0_to_5(ctx);
	if (rc != VCP_OK) {
		vcp_capture_ro_diag(ctx);
		ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF, ctx->orig_core_iova);
		ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF, ctx->orig_core_span);
		(void)vcp_invoke_smc4(ctx, VCP_SMC_DAPC_CTRL, 0ull, 0ull, 0ull, &ctx->dapc_off_res);
		ctx->dapc_enabled = false;
		(void)vcp_hyp_cleanup_live(ctx, false, map_start, map_span, start_pack, end_pack);
		return vcp_hyp_fail_quarantine(ctx, rc);
	}
	ctx->hyp_step = VCP_HYP_STEP_CLK_SYNC_OK;

	/*
	 * Sol R17-9 §3 #10 & §5: record release_pending BEFORE issuing RESET_RELEASE!
	 * BL31 outer wrapper ignores internal init failure and still releases core0; on any
	 * non-zero return do NOT blindly unmap/free live mappings!
	 */
	memset(&ctx->release_res, 0, sizeof(ctx->release_res));
	ctx->release_pending = true;
	ctx->reset_released = true;
	ctx->el2_pending = true;
	ctx->hyp_step = VCP_HYP_STEP_RELEASE_PENDING;
	(void)vcp_invoke_smc4(ctx, VCP_SMC_RESET_CTRL, 3ull, 1ull, 0ull, &ctx->release_res);
	ctx->el2_pending = false;
	if (ctx->release_res.r0 != 0ull) {
		vcp_capture_ro_diag(ctx);
		return vcp_hyp_fail_quarantine(ctx, VCP_ERR_SMC);
	}
	ctx->state = VCP_ST_RELEASED;

	/* Poll READY0 / READY1 (4000 ms default), independently checking each arrived payload */
	int ready_rc = vcp_poll_ready_strict(ctx, ready_timeout_ms);
	if (ready_rc == VCP_OK) {
		ctx->state = VCP_ST_READY;
		ctx->hyp_step = VCP_HYP_STEP_READY_OK;
		ctx->p1a2_used_wsff = do_wsff;
		if (do_wsff) {
			/* Sol R17-11 §6 Hypothesis A: single stock vcp_A_notify_ws write (vcp.ko 0x38a4) */
			ops->mmio_wr(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_CLR_SPM_OFF, 0xffu);
		}

		/*
		 * Sol R17-10 §2 #2-5 (P1a-2b): after READY1, hart0/hart1 still finish dual-hart
		 * startup sync via core0+0x5c loop (FW 0xb78c..0xb798). Run bounded <=200ms RO
		 * startup-settle sampling WITHOUT writing +0x5c or acking mbox3 bit12 logger!
		 */
		uint64_t ts0 = ops->now_us(ops->ctx);
		uint32_t consec = 0u;
		uint32_t prev_pc0 = 0u, prev_tbuf = 0u;
		for (;;) {
			uint64_t el = ops->now_us(ops->ctx) - ts0;
			struct vcp_hart_snap snap;
			memset(&snap, 0, sizeof(snap));
			vcp_sample_hart_snap(ops, el, &snap);
			uint32_t tbuf = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_TBUF_WPTR_OFF);
			if (ctx->settle_samples == 0u) {
				ctx->settle_first = snap;
				ctx->ro_ext.pc0_min = snap.pc0;
				ctx->ro_ext.pc0_max = snap.pc0;
				ctx->ro_ext.pc0_uniq[0] = snap.pc0;
				ctx->ro_ext.pc0_uniq_cnt = 1u;
				ctx->ro_ext.tbuf_first = tbuf;
				prev_pc0 = snap.pc0;
				prev_tbuf = tbuf;
			} else {
				if (snap.pc0 < ctx->ro_ext.pc0_min) ctx->ro_ext.pc0_min = snap.pc0;
				if (snap.pc0 > ctx->ro_ext.pc0_max) ctx->ro_ext.pc0_max = snap.pc0;
				if (snap.pc0 != prev_pc0) {
					ctx->ro_ext.pc0_changes++;
					prev_pc0 = snap.pc0;
				}
				bool seen = false;
				for (uint32_t u = 0u; u < ctx->ro_ext.pc0_uniq_cnt; u++) {
					if (ctx->ro_ext.pc0_uniq[u] == snap.pc0) {
						seen = true;
						break;
					}
				}
				if (!seen && ctx->ro_ext.pc0_uniq_cnt < 4u) {
					ctx->ro_ext.pc0_uniq[ctx->ro_ext.pc0_uniq_cnt++] = snap.pc0;
				}
				if (tbuf != prev_tbuf) {
					ctx->ro_ext.tbuf_changes++;
					prev_tbuf = tbuf;
				}
			}
			ctx->ro_ext.tbuf_last = tbuf;
			ctx->settle_last = snap;
			ctx->settle_samples++;
			ctx->settle_elapsed_us = snap.t_us;
			if (!ctx->settle_logger_valid) {
				vcp_sample_logger_ro(ops, snap.mbox3_st,
				    &ctx->settle_logger_valid, ctx->settle_logger_words);
			}
			bool out_of_sync_loop = (snap.pc0 < VCP_FW_SYNC_LOOP_LO ||
			    snap.pc0 > VCP_FW_SYNC_LOOP_HI);
			if (snap.sync == VCP_BOOT_SYNC_BOTH_HARTS && out_of_sync_loop) {
				consec++;
				if (consec >= VCP_STARTUP_SETTLE_CONSEC) {
					ctx->settle_converged = true;
					break;
				}
			} else {
				consec = 0u;
			}
			if (el >= VCP_STARTUP_SETTLE_MAX_US) {
				break;
			}
			ops->udelay(ops->ctx, 1000u);
		}
		if (!ctx->settle_logger_valid) {
			vcp_sample_logger_ro(ops, ctx->settle_last.mbox3_st,
			    &ctx->settle_logger_valid, ctx->settle_logger_words);
		}
		/* P1a-2c RO burst: 16x back-to-back PC0 + TBUF_WPTR + extended core0 latch/res/wdt */
		ctx->ro_ext.b2b_tbuf_first = ops->mmio_rd(ops->ctx,
		    VCP_CORE0_BASE + VCP_CORE0_TBUF_WPTR_OFF);
		uint32_t b2b_uniq = 0u;
		for (uint32_t bi = 0u; bi < 16u; bi++) {
			uint32_t p = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_PC_OFF);
			ctx->ro_ext.b2b_pc0[bi] = p;
			bool dup = false;
			for (uint32_t bj = 0u; bj < bi; bj++) {
				if (ctx->ro_ext.b2b_pc0[bj] == p) {
					dup = true;
					break;
				}
			}
			if (!dup) b2b_uniq++;
		}
		ctx->ro_ext.b2b_pc0_uniq_cnt = b2b_uniq;
		ctx->ro_ext.b2b_tbuf_last = ops->mmio_rd(ops->ctx,
		    VCP_CORE0_BASE + VCP_CORE0_TBUF_WPTR_OFF);
		ctx->ro_ext.r1c = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_R1C_OFF);
		ctx->ro_ext.r20 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_RES20_OFF);
		ctx->ro_ext.r24 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_RES24_OFF);
		ctx->ro_ext.r28 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_RES28_OFF);
		ctx->ro_ext.r2c = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_RES2C_OFF);
		ctx->ro_ext.r30 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_WDT_IRQ_OFF);
		ctx->ro_ext.r34 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_WDT_CFG_OFF);
		ctx->ro_ext.r38 = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_WDT_R38_OFF);
		ctx->ro_ext.tbuf_post = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_TBUF_WPTR_OFF);
		ctx->ro_ext.pc0_latch = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_PC_LATCH_OFF);
		ctx->ro_ext.lr0_latch = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_LR_LATCH_OFF);
		ctx->ro_ext.sp0_latch = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SP_LATCH_OFF);
		ctx->ro_ext.h1_lr = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_H1LR_OFF);
		ctx->ro_ext.h1_sp = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_MON_H1SP_OFF);
		ctx->ro_ext.h1_pc_latch = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_H1PC_LATCH_OFF);
		ctx->ro_ext.dbg_ctrl = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_DBG_CTRL_OFF);
		ctx->ro_ext.h1_lr_latch = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_H1LR_LATCH_OFF);
		ctx->ro_ext.h1_sp_latch = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_H1SP_LATCH_OFF);
		for (uint32_t ti = 0u; ti < 8u; ti++) {
			ctx->ro_ext.tbuf_win[ti] = ops->mmio_rd(ops->ctx,
			    VCP_CORE0_BASE + VCP_CORE0_TBUF_DATA_OFF + ti * 4ull);
		}
		ctx->ro_ext.post_valid = true;
	} else {
		/* Capture strictly RO snapshot BEFORE halt while DAPC & clocks are ON */
		vcp_capture_ro_diag(ctx);
	}

	int query_rc = VCP_OK;
	if (ready_rc == VCP_OK && do_query) {
		query_rc = vcp_p1b_query_cap_on_live(ctx, query_id, query_timeout_ms,
		    allow_c005_type6, shm0_va, shm0_bytes, out_buf, out_cap);
	} else if (ready_rc == VCP_OK && do_p2a_init) {
		query_rc = vcp_p2a_lifecycle_on_live(ctx, query_timeout_ms,
		    shm0_va, shm0_bytes, d8_page_pas, d8_page_count,
		    do_p2a_sps, bs_pa, bs_bytes);
	}

	/* Immediate bounded PM halt handshake: ONLY stock bit17 (0x20000), NEVER bit16/bit5! */
	ctx->state = VCP_ST_STOP_REQUESTED;
	ops->mmio_wr(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_GIPC4_SETCLR_OFF, VCP_GIPC4_HALT_BIT);

	static const uint32_t kTraceMarksUs[VCP_HALT_TRACE_SLOTS] = { 0u, 1000u, 10000u, 50000u };
	uint32_t next_trace = 0u;
	uint64_t t0 = ops->now_us(ops->ctx);
	bool gpr_ok = false;
	for (;;) {
		uint64_t el = ops->now_us(ops->ctx) - t0;
		if (next_trace < VCP_HALT_TRACE_SLOTS && el >= kTraceMarksUs[next_trace]) {
			vcp_sample_hart_snap(ops, el, &ctx->halt_trace[next_trace]);
			ctx->halt_gpr_final = ctx->halt_trace[next_trace].gpr0;
			ctx->halt_gpr1_final = ctx->halt_trace[next_trace].gpr1;
			ctx->halt_status_final = ctx->halt_trace[next_trace].status;
			next_trace++;
		}
		uint32_t gpr = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_REBOOT_GPR_OFF);
		ctx->halt_gpr_final = gpr;
		if (gpr == VCP_REBOOT_GPR_OK) {
			ctx->halt_gpr1_final = ops->mmio_rd(ops->ctx,
			    VCP_CORE0_BASE + VCP_CORE0_REBOOT_GPR1_OFF);
			if (next_trace < VCP_HALT_TRACE_SLOTS) {
				vcp_sample_hart_snap(ops, el, &ctx->halt_trace[next_trace]);
			}
			gpr_ok = true;
			break;
		}
		if (el >= 50000ull) {
			if (next_trace < VCP_HALT_TRACE_SLOTS) {
				vcp_sample_hart_snap(ops, el, &ctx->halt_trace[next_trace]);
			}
			ctx->halt_gpr1_final = ops->mmio_rd(ops->ctx,
			    VCP_CORE0_BASE + VCP_CORE0_REBOOT_GPR1_OFF);
			break;
		}
		ops->udelay(ops->ctx, 10u);
	}
	if (!gpr_ok) {
		if (!ctx->ro_diag.valid) {
			vcp_capture_ro_diag(ctx);
		}
		return vcp_hyp_fail_quarantine(ctx,
		    (ready_rc != VCP_OK) ? ready_rc : VCP_ERR_HALT_TIMEOUT);
	}
	ops->udelay(ops->ctx, 10u);

	/* Sol R17-10 §2 #10: stock ko 0x1060 compares FULL STATUS == 0x7 (not masked & 7!) */
	uint64_t t1 = ops->now_us(ops->ctx);
	bool st_ok = false;
	for (;;) {
		uint32_t st = ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_STATUS_OFF);
		ctx->halt_status_final = st;
		if (st == VCP_CORE0_STATUS_HALTED) {
			st_ok = true;
			break;
		}
		if (ops->now_us(ops->ctx) - t1 >= 500000ull) {
			break;
		}
		ops->udelay(ops->ctx, 100u);
	}
	if (!st_ok) {
		if (!ctx->ro_diag.valid) {
			vcp_capture_ro_diag(ctx);
		}
		return vcp_hyp_fail_quarantine(ctx,
		    (ready_rc != VCP_OK) ? ready_rc : VCP_ERR_HALT_TIMEOUT);
	}
	ctx->hyp_step = VCP_HYP_STEP_HALT_OK;

	/* Restore core0+0x44/+0x48 while DAPC still ON, then RESET_SET -> DAPC_OFF */
	ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF, ctx->orig_core_iova);
	ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF, ctx->orig_core_span);

	memset(&ctx->reset_set_res, 0, sizeof(ctx->reset_set_res));
	(void)vcp_invoke_smc4(ctx, VCP_SMC_RESET_CTRL, 2ull, 1ull, 0ull, &ctx->reset_set_res);
	if (ctx->reset_set_res.r0 != 0ull) {
		return vcp_hyp_fail_quarantine(ctx, VCP_ERR_SMC);
	}
	ctx->release_pending = false;
	ctx->reset_released = false;
	ctx->hyp_step = VCP_HYP_STEP_RESET_SET_OK;

	memset(&ctx->dapc_off_res, 0, sizeof(ctx->dapc_off_res));
	(void)vcp_invoke_smc4(ctx, VCP_SMC_DAPC_CTRL, 0ull, 0ull, 0ull, &ctx->dapc_off_res);
	if (ctx->dapc_off_res.r0 != 0ull) {
		return vcp_hyp_fail_quarantine(ctx, VCP_ERR_SMC);
	}
	ctx->dapc_enabled = false;
	ctx->state = VCP_ST_QUIESCED;
	ctx->hyp_step = VCP_HYP_STEP_DAPC_OFF_OK;

	/* ONLY AFTER core is confirmed halted + RESET_SET + DAPC_OFF: hyp unmap + bank0 restore */
	int urc = vcp_hyp_cleanup_live(ctx, false, map_start, map_span, start_pack, end_pack);
	if (urc != VCP_OK) {
		return urc;
	}
	if (ready_rc != VCP_OK) {
		/* Quarantine even after clean halt+unmap so no retry happens before cold reset */
		return vcp_hyp_fail_quarantine(ctx, ready_rc);
	}
	if (query_rc != VCP_OK) {
		return vcp_hyp_fail_quarantine(ctx, query_rc);
	}
	ctx->hyp_step = VCP_HYP_STEP_READY_STOPPED_COLD;
	ctx->state = VCP_ST_READY_SEEN_AND_STOPPED_COLD;
	ctx->last_error = VCP_OK;
	return VCP_OK;
}

int
vcp_p1a_run_hyp_ready_cold(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms,
    bool do_bank_init, bool do_irq_off)
{
	return vcp_p1a_run_hyp_session_cold(ctx, ready_timeout_ms, do_bank_init, do_irq_off, false,
	    false, 0u, 0u, false, false, false, NULL, 0u, NULL, 0u, 0ull, 0u, NULL, 0u);
}

int
vcp_p1a_run_hyp_ready_wsff_cold(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms)
{
	return vcp_p1a_run_hyp_session_cold(ctx, ready_timeout_ms, true, true, true,
	    false, 0u, 0u, false, false, false, NULL, 0u, NULL, 0u, 0ull, 0u, NULL, 0u);
}

int
vcp_p1b_run_hyp_query_cold(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms,
    uint32_t query_id, uint32_t query_timeout_ms, bool allow_c005_type6,
    const void *shm0_va, uint32_t shm0_bytes, void *out_buf, uint32_t out_cap)
{
	uint32_t want = (query_id == VCP_VDEC_QUERY_ID_8) ? VCP_QCAP_QUERY8_BYTES
	    : (query_id == VCP_VDEC_QUERY_ID_9) ? VCP_QCAP_QUERY9_BYTES : 0u;
	if (ctx == NULL || want == 0u || shm0_va == NULL || out_buf == NULL || out_cap < want) {
		return VCP_ERR_BAD_ARG;
	}
	/* Variant B (bank1..4 INIT + IRQ_OFF) + single no-instance QUERY_CAP, cold-reset only */
	return vcp_p1a_run_hyp_session_cold(ctx, ready_timeout_ms, true, true, false,
	    true, query_id, query_timeout_ms, allow_c005_type6, false, false,
	    (void *)(uintptr_t)shm0_va, shm0_bytes, NULL, 0u, 0ull, 0u, out_buf, out_cap);
}

int
vcp_p2a_run_hyp_init_deinit_cold(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms,
    uint32_t ipi_timeout_ms, const void *shm0_va, uint32_t shm0_bytes,
    const uint64_t *d8_page_pas, uint32_t d8_page_count)
{
	if (ctx == NULL || shm0_va == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	return vcp_p1a_run_hyp_session_cold(ctx, ready_timeout_ms, true, true, false,
	    false, 0u, ipi_timeout_ms, true, true, false,
	    (void *)(uintptr_t)shm0_va, shm0_bytes, d8_page_pas, d8_page_count,
	    0ull, 0u, NULL, 0u);
}

int
vcp_p2a_run_hyp_sps_cold(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms,
    uint32_t ipi_timeout_ms, void *shm0_va, uint32_t shm0_bytes,
    const uint64_t *d8_page_pas, uint32_t d8_page_count,
    uint64_t bs_pa, uint32_t bs_bytes)
{
	if (ctx == NULL || shm0_va == NULL || bs_pa == 0ull || bs_bytes == 0u ||
	    bs_bytes > VCP_PAGE_4K) {
		return VCP_ERR_BAD_ARG;
	}
	return vcp_p1a_run_hyp_session_cold(ctx, ready_timeout_ms, true, true, false,
	    false, 0u, ipi_timeout_ms, true, true, true,
	    shm0_va, shm0_bytes, d8_page_pas, d8_page_count,
	    bs_pa, bs_bytes, NULL, 0u);
}

/* Exact PD21 (VDE0) & PD22 (VDE1) tables from mtk-scpsys-mt6895.ko (Sol R17-12 §2) */
struct vcp_vde_dom_desc {
	uint32_t spm_off;
	uint64_t cg_base;
	uint32_t bp_set_off[4];
	uint32_t bp_clr_off[4];
	uint32_t bp_sta_off[4];
	uint32_t bp_mask[4];
};

static const struct vcp_vde_dom_desc kVdeDomVde0 = {
	VCP_SPM_VDE0_OFF,
	VCP_VDE0_CG_BASE,
	{ VCP_IFR_MMSYS0_SET_OFF, VCP_IFR_MMSYS1_SET_OFF, VCP_IFR_MMSYS0_SET_OFF, VCP_IFR_MMSYS1_SET_OFF },
	{ VCP_IFR_MMSYS0_CLR_OFF, VCP_IFR_MMSYS1_CLR_OFF, VCP_IFR_MMSYS0_CLR_OFF, VCP_IFR_MMSYS1_CLR_OFF },
	{ VCP_IFR_MMSYS0_STA_OFF, VCP_IFR_MMSYS1_STA_OFF, VCP_IFR_MMSYS0_STA_OFF, VCP_IFR_MMSYS1_STA_OFF },
	{ 0x00000400u, 0x44000000u, 0x00000800u, 0x88000000u },
};

static const struct vcp_vde_dom_desc kVdeDomVde1 = {
	VCP_SPM_VDE1_OFF,
	VCP_VDE1_CG_BASE,
	{ VCP_IFR_MMSYS0_SET_OFF, VCP_IFR_MMSYS1_SET_OFF, VCP_IFR_MMSYS0_SET_OFF, VCP_IFR_MMSYS1_SET_OFF },
	{ VCP_IFR_MMSYS0_CLR_OFF, VCP_IFR_MMSYS1_CLR_OFF, VCP_IFR_MMSYS0_CLR_OFF, VCP_IFR_MMSYS1_CLR_OFF },
	{ VCP_IFR_MMSYS0_STA_OFF, VCP_IFR_MMSYS1_STA_OFF, VCP_IFR_MMSYS0_STA_OFF, VCP_IFR_MMSYS1_STA_OFF },
	{ 0x00100000u, 0x01000000u, 0x00200000u, 0x02000000u },
};

static bool
vcp_poll_masked_eq(const struct vcp_hw_ops *ops, uint64_t phys, uint32_t mask,
    uint32_t want, uint32_t timeout_us)
{
	uint64_t t0 = ops->now_us(ops->ctx);
	for (;;) {
		if ((ops->mmio_rd(ops->ctx, phys) & mask) == want) {
			return true;
		}
		if (ops->now_us(ops->ctx) - t0 >= timeout_us) {
			return false;
		}
		ops->udelay(ops->ctx, 10u);
	}
}

static int
vcp_vde_dom_power_on(const struct vcp_hw_ops *ops, const struct vcp_vde_dom_desc *d,
    uint32_t timeout_us, uint32_t step_base, uint32_t *out_step)
{
	uint64_t ctl_pa = VCP_SPM_BASE + d->spm_off;
	uint32_t v = ops->mmio_rd(ops->ctx, ctl_pa);
	*out_step = step_base + 1u;
	v |= VCP_SPM_PWR_ON;
	ops->mmio_wr(ops->ctx, ctl_pa, v);
	v |= VCP_SPM_PWR_ON_2ND;
	ops->mmio_wr(ops->ctx, ctl_pa, v);

	*out_step = step_base + 2u;
	if (!vcp_poll_masked_eq(ops, ctl_pa, VCP_SPM_PWR_ACK_BOTH, VCP_SPM_PWR_ACK_BOTH,
	    timeout_us)) {
		return VCP_ERR_PWR_TIMEOUT;
	}
	ops->udelay(ops->ctx, 100u);

	*out_step = step_base + 3u;
	v = ops->mmio_rd(ops->ctx, ctl_pa);
	v &= ~VCP_SPM_PWR_CLK_DIS;
	ops->mmio_wr(ops->ctx, ctl_pa, v);
	v &= ~VCP_SPM_PWR_ISO;
	ops->mmio_wr(ops->ctx, ctl_pa, v);
	v |= VCP_SPM_PWR_RST_B;
	ops->mmio_wr(ops->ctx, ctl_pa, v);

	/* Stock PD21/22 subsys clock = LARB gate bit0 ONLY (setclr_inv: SET=ON) */
	*out_step = step_base + 4u;
	ops->mmio_wr(ops->ctx, d->cg_base + VCP_VDE_CG_LARB_SET_OFF, 1u);

	*out_step = step_base + 5u;
	v = ops->mmio_rd(ops->ctx, ctl_pa);
	v &= ~VCP_SPM_SRAM_PDN;
	ops->mmio_wr(ops->ctx, ctl_pa, v);
	if (!vcp_poll_masked_eq(ops, ctl_pa, VCP_SPM_SRAM_PDN_ACK, 0u, timeout_us)) {
		return VCP_ERR_PWR_TIMEOUT;
	}

	/* Release 4-stage bus-protect in reverse order; BUS_PROT_IGN ignores clear ACK */
	*out_step = step_base + 6u;
	for (int s = 3; s >= 0; s--) {
		ops->mmio_wr(ops->ctx, VCP_INFRACFG_BASE + d->bp_clr_off[s], d->bp_mask[s]);
	}
	return VCP_OK;
}

static int
vcp_vde_dom_power_off(const struct vcp_hw_ops *ops, const struct vcp_vde_dom_desc *d,
    uint32_t timeout_us, uint32_t step_base, uint32_t *out_step)
{
	/* Set 4-stage bus-protect in forward order and wait for full STA mask ACK */
	for (uint32_t s = 0u; s < 4u; s++) {
		*out_step = step_base + 1u + s;
		ops->mmio_wr(ops->ctx, VCP_INFRACFG_BASE + d->bp_set_off[s], d->bp_mask[s]);
		if (!vcp_poll_masked_eq(ops, VCP_INFRACFG_BASE + d->bp_sta_off[s],
		    d->bp_mask[s], d->bp_mask[s], timeout_us)) {
			return VCP_ERR_PWR_TIMEOUT;
		}
	}

	uint64_t ctl_pa = VCP_SPM_BASE + d->spm_off;
	*out_step = step_base + 5u;
	uint32_t v = ops->mmio_rd(ops->ctx, ctl_pa);
	v |= VCP_SPM_SRAM_PDN;
	ops->mmio_wr(ops->ctx, ctl_pa, v);
	if (!vcp_poll_masked_eq(ops, ctl_pa, VCP_SPM_SRAM_PDN_ACK, VCP_SPM_SRAM_PDN_ACK,
	    timeout_us)) {
		return VCP_ERR_PWR_TIMEOUT;
	}

	/* Disable subsys LARB gate bit0 (setclr_inv: CLR=OFF) */
	*out_step = step_base + 6u;
	ops->mmio_wr(ops->ctx, d->cg_base + VCP_VDE_CG_LARB_CLR_OFF, 1u);

	*out_step = step_base + 7u;
	v = ops->mmio_rd(ops->ctx, ctl_pa);
	v |= VCP_SPM_PWR_ISO;
	ops->mmio_wr(ops->ctx, ctl_pa, v);
	v &= ~VCP_SPM_PWR_RST_B;
	ops->mmio_wr(ops->ctx, ctl_pa, v);
	v |= VCP_SPM_PWR_CLK_DIS;
	ops->mmio_wr(ops->ctx, ctl_pa, v);
	v &= ~VCP_SPM_PWR_ON;
	ops->mmio_wr(ops->ctx, ctl_pa, v);
	v &= ~VCP_SPM_PWR_ON_2ND;
	ops->mmio_wr(ops->ctx, ctl_pa, v);

	*out_step = step_base + 8u;
	if (!vcp_poll_masked_eq(ops, ctl_pa, VCP_SPM_PWR_ACK_BOTH, 0u, timeout_us)) {
		return VCP_ERR_PWR_TIMEOUT;
	}
	return VCP_OK;
}

int
vcp_p2a_vde_power_cycle_cold(struct vcp_p1a_ctx *ctx, uint32_t timeout_us)
{
	if (ctx == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (ctx->state == VCP_ST_QUARANTINED) {
		return VCP_ERR_QUARANTINED;
	}
	if (ctx->vde_pwr.attempted || ctx->p1a2_attempted) {
		ctx->last_error = VCP_ERR_NOT_READY;
		return VCP_ERR_NOT_READY;
	}
	const struct vcp_hw_ops *ops = &ctx->ops;
	if (ops->mmio_rd == NULL || ops->mmio_wr == NULL ||
	    ops->udelay == NULL || ops->now_us == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (timeout_us == 0u || timeout_us > 500000u) {
		timeout_us = 50000u;
	}

	struct vcp_vde_pwr_res *vr = &ctx->vde_pwr;
	memset(vr, 0, sizeof(*vr));
	vr->e6c_pre = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
	vr->cg0_pre = ops->mmio_rd(ops->ctx, VCP_MMINFRA_CFG_BASE + VCP_MMINFRA_CG0_STA_OFF);
	vr->cfg16_pre = ops->mmio_rd(ops->ctx, VCP_TOPCKGEN_BASE + VCP_TOPCKGEN_CFG16_OFF);
	vr->spm_cfg_pre = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_PWR_CFG_EN_OFF);
	vr->pre_e34 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_VDE0_OFF);
	vr->pre_e38 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_VDE1_OFF);
	vr->pre_ifr0 = ops->mmio_rd(ops->ctx, VCP_INFRACFG_BASE + VCP_IFR_MMSYS0_STA_OFF);
	vr->pre_ifr1 = ops->mmio_rd(ops->ctx, VCP_INFRACFG_BASE + VCP_IFR_MMSYS1_STA_OFF);

	/* Pre-write RO guards: parent MM_INFRA + SMI bclk + vdec_ck unmasked + VDE0/1 clean OFF */
	if (!vcp_spm_mminfra_is_on(vr->e6c_pre) || !vcp_bclk_is_on(vr->cg0_pre) ||
	    (vr->cfg16_pre & VCP_VDEC_SEL_PDN_BIT) != 0u ||
	    (vr->cfg16_pre & 0xfu) == 0u ||
	    vr->pre_e34 != VCP_SPM_VDE_CLEAN_OFF ||
	    vr->pre_e38 != VCP_SPM_VDE_CLEAN_OFF) {
		vr->rc = VCP_ERR_NOT_READY;
		ctx->last_error = VCP_ERR_NOT_READY;
		return VCP_ERR_NOT_READY;
	}

	/* Latch cold-reset-only & one-shot BEFORE the very first SPM MMIO write! */
	uint64_t t0 = ops->now_us(ops->ctx);
	vr->attempted = true;
	ctx->cold_reset_only = true;
	vr->step = 1u;

	if ((vr->spm_cfg_pre & 1u) == 0u) {
		ops->mmio_wr(ops->ctx, VCP_SPM_BASE + VCP_SPM_PWR_CFG_EN_OFF,
		    (vr->spm_cfg_pre & ~0xffff0001u) | 0x0b160001u);
		vr->unlocked_spm = true;
	}

	int rc = vcp_vde_dom_power_on(ops, &kVdeDomVde0, timeout_us, 10u, &vr->step);
	if (rc != VCP_OK) {
		vr->post_e34 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_VDE0_OFF);
		vr->post_e38 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_VDE1_OFF);
		vr->post_e6c = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
		vr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
		vr->rc = rc;
		ctx->state = VCP_ST_QUARANTINED;
		ctx->last_error = rc;
		return rc;
	}
	vr->vde0_on = true;

	rc = vcp_vde_dom_power_on(ops, &kVdeDomVde1, timeout_us, 20u, &vr->step);
	if (rc != VCP_OK) {
		/* Never skip past failure or turn off shared parent MM_INFRA; quarantine with ledger */
		vr->post_e34 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_VDE0_OFF);
		vr->post_e38 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_VDE1_OFF);
		vr->post_e6c = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
		vr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
		vr->rc = rc;
		ctx->state = VCP_ST_QUARANTINED;
		ctx->last_error = rc;
		return rc;
	}
	vr->vde1_on = true;

	/* Strictly read-only snapshot of verified ctl ACK & CG status while ON (zero unknown VLD reads) */
	vr->step = 30u;
	vr->on_e34 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_VDE0_OFF);
	vr->on_e38 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_VDE1_OFF);
	vr->on_ifr0 = ops->mmio_rd(ops->ctx, VCP_INFRACFG_BASE + VCP_IFR_MMSYS0_STA_OFF);
	vr->on_ifr1 = ops->mmio_rd(ops->ctx, VCP_INFRACFG_BASE + VCP_IFR_MMSYS1_STA_OFF);
	vr->on_vde0_cg_core = ops->mmio_rd(ops->ctx, VCP_VDE0_CG_BASE + VCP_VDE_CG_CORE_STA_OFF);
	vr->on_vde0_cg_larb = ops->mmio_rd(ops->ctx, VCP_VDE0_CG_BASE + VCP_VDE_CG_LARB_SET_OFF);
	vr->on_vde0_cg_lat = ops->mmio_rd(ops->ctx, VCP_VDE0_CG_BASE + VCP_VDE_CG_LAT_STA_OFF);
	vr->on_vde1_cg_core = ops->mmio_rd(ops->ctx, VCP_VDE1_CG_BASE + VCP_VDE_CG_CORE_STA_OFF);
	vr->on_vde1_cg_larb = ops->mmio_rd(ops->ctx, VCP_VDE1_CG_BASE + VCP_VDE_CG_LARB_SET_OFF);
	vr->on_vde1_cg_lat = ops->mmio_rd(ops->ctx, VCP_VDE1_CG_BASE + VCP_VDE_CG_LAT_STA_OFF);

	/* Reverse power-off: VDE1 (PD22) -> VDE0 (PD21); NEVER touch MM_INFRA */
	rc = vcp_vde_dom_power_off(ops, &kVdeDomVde1, timeout_us, 40u, &vr->step);
	if (rc != VCP_OK) {
		vr->post_e34 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_VDE0_OFF);
		vr->post_e38 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_VDE1_OFF);
		vr->post_ifr0 = ops->mmio_rd(ops->ctx, VCP_INFRACFG_BASE + VCP_IFR_MMSYS0_STA_OFF);
		vr->post_ifr1 = ops->mmio_rd(ops->ctx, VCP_INFRACFG_BASE + VCP_IFR_MMSYS1_STA_OFF);
		vr->post_e6c = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
		vr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
		vr->rc = rc;
		ctx->state = VCP_ST_QUARANTINED;
		ctx->last_error = rc;
		return rc;
	}
	vr->vde1_on = false;

	rc = vcp_vde_dom_power_off(ops, &kVdeDomVde0, timeout_us, 50u, &vr->step);
	vr->post_e34 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_VDE0_OFF);
	vr->post_e38 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_VDE1_OFF);
	vr->post_ifr0 = ops->mmio_rd(ops->ctx, VCP_INFRACFG_BASE + VCP_IFR_MMSYS0_STA_OFF);
	vr->post_ifr1 = ops->mmio_rd(ops->ctx, VCP_INFRACFG_BASE + VCP_IFR_MMSYS1_STA_OFF);
	vr->post_e6c = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_MM_INFRA_OFF);
	vr->post_f34 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_F34_OFF);
	vr->post_f38 = ops->mmio_rd(ops->ctx, VCP_SPM_BASE + VCP_SPM_F38_OFF);
	vr->elapsed_us = (uint32_t)(ops->now_us(ops->ctx) - t0);
	if (rc != VCP_OK) {
		vr->rc = rc;
		ctx->state = VCP_ST_QUARANTINED;
		ctx->last_error = rc;
		return rc;
	}
	vr->vde0_on = false;
	vr->ok = true;
	vr->step = 60u;
	vr->rc = VCP_OK;
	ctx->state = VCP_ST_HYP_RESTORED_COLD; /* keep cold_reset_only=true; block RETURN on first flight */
	ctx->last_error = VCP_OK;
	return VCP_OK;
}

int
vcp_p1a_probe_hyp_ffa5_idemp_cold(struct vcp_p1a_ctx *ctx)
{
	if (ctx == NULL) {
		return VCP_ERR_BAD_ARG;
	}
	if (ctx->state == VCP_ST_QUARANTINED) {
		return VCP_ERR_QUARANTINED;
	}
	if (!ctx->hyp_rules_registered || ctx->state != VCP_ST_HYP_RESTORED_COLD) {
		ctx->last_error = VCP_ERR_NOT_READY;
		return VCP_ERR_NOT_READY;
	}
	memset(ctx->ffa5_idemp_res, 0, sizeof(ctx->ffa5_idemp_res));
	ctx->hyp_idemp_ok_mask = 0u;
	ctx->cold_reset_only = true;
	ctx->el2_pending = true;
	ctx->hyp_step = VCP_HYP_STEP_IDEMP_PENDING;

	for (uint32_t i = 0u; i < VCP_HYP_RULE_COUNT; i++) {
		uint32_t pfn = 0u, pages = 0u;
		int vrc = vcp_encode_hyp_rule(kVcpHypRules[i].base, kVcpHypRules[i].size,
		    &pfn, &pages);
		if (vrc != VCP_OK) {
			return vcp_hyp_fail_quarantine(ctx, vrc);
		}
		struct vcp_smc_res r = { 0, 0, 0, 0 };
		(void)vcp_invoke_smc4(ctx, VCP_SMC_IOMMU_HYP_RULE,
		    (uint64_t)pfn, (uint64_t)pages, VCP_HYP_PLAT_ID, &r);
		ctx->ffa5_idemp_res[i] = r;
		if (r.r0 != 0ull) {
			/* Stop on first non-zero repeat registration and report exact raw r0..r3 */
			ctx->el2_pending = false;
			ctx->last_error = VCP_ERR_SMC;
			return VCP_ERR_SMC;
		}
		ctx->hyp_idemp_ok_mask |= (1u << i);
	}
	ctx->el2_pending = false;
	ctx->hyp_step = VCP_HYP_STEP_IDEMP_OK;
	ctx->last_error = VCP_OK;
	return VCP_OK;
}

int
vcp_p1a_start_ready_only(struct vcp_p1a_ctx *ctx, uint32_t ready_timeout_ms)
{
	if (ctx == NULL) return VCP_ERR_BAD_ARG;
	if (ctx->state == VCP_ST_QUARANTINED) return VCP_ERR_QUARANTINED;
	if (ready_timeout_ms == 0u || ready_timeout_ms > 5000u) {
		ready_timeout_ms = 4000u;
	}

	int rc = vcp_p1a_check_ro_guards(ctx);
	if (rc != VCP_OK) {
		ctx->last_error = rc;
		return rc;
	}
	rc = vcp_p1a_map_all_regions(ctx);
	if (rc != VCP_OK) {
		int urc = vcp_p1a_unmap_and_restore_mdp(ctx);
		ctx->state = (urc == VCP_OK) ? VCP_ST_OFF : VCP_ST_QUARANTINED;
		ctx->last_error = (urc == VCP_OK) ? rc : urc;
		return ctx->last_error;
	}

	const struct vcp_hw_ops *ops = &ctx->ops;
	uint64_t r0 = 0, r1 = 0;

	/* Enable DAPC before touching VCP cfg/core/mailbox (Sol R17-3 §6) */
	int64_t sret = ops->smc(ops->ctx, VCP_SMC_DAPC_CTRL, 1ull, 0ull, 0ull, &r0, &r1);
	if (sret != 0 || r0 != 0ull) {
		int urc = vcp_p1a_unmap_and_restore_mdp(ctx);
		ctx->state = (urc == VCP_OK) ? VCP_ST_OFF : VCP_ST_QUARANTINED;
		ctx->last_error = (urc == VCP_OK) ? VCP_ERR_SMC : urc;
		return ctx->last_error;
	}
	ctx->dapc_enabled = true;
	ctx->state = VCP_ST_DAPC_ON;

	/* Check for stale READY events BEFORE releasing VCP reset (Sol R17-3 §B6) */
	uint32_t m1_stale = ops->mmio_rd(ops->ctx, VCP_MBOX1_BASE + VCP_MBOX1_CLR_OFF);
	uint32_t m3_stale = ops->mmio_rd(ops->ctx, VCP_MBOX3_BASE + VCP_MBOX3_CLR_OFF);
	if ((m1_stale & VCP_MBOX1_READY0_MASK) != 0u || (m3_stale & VCP_MBOX3_READY1_MASK) != 0u) {
		(void)ops->smc(ops->ctx, VCP_SMC_DAPC_CTRL, 0ull, 0ull, 0ull, &r0, &r1);
		ctx->dapc_enabled = false;
		int urc = vcp_p1a_unmap_and_restore_mdp(ctx);
		ctx->state = (urc == VCP_OK) ? VCP_ST_OFF : VCP_ST_QUARANTINED;
		ctx->last_error = VCP_ERR_STALE_MBOX;
		return VCP_ERR_STALE_MBOX;
	}
	ctx->state = VCP_ST_OWNED_MAILBOX;

	/* Write core0+0x44 = PACK(minIOVA), core0+0x48 = mapped_span and readback */
	ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF, ctx->packed_iova);
	ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF, (uint32_t)ctx->mapped_span);
	if (ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF) != ctx->packed_iova ||
	    ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF) != (uint32_t)ctx->mapped_span) {
		(void)ops->smc(ops->ctx, VCP_SMC_DAPC_CTRL, 0ull, 0ull, 0ull, &r0, &r1);
		ctx->dapc_enabled = false;
		int urc = vcp_p1a_unmap_and_restore_mdp(ctx);
		ctx->state = (urc == VCP_OK) ? VCP_ST_OFF : VCP_ST_QUARANTINED;
		ctx->last_error = VCP_ERR_NOT_READY;
		return VCP_ERR_NOT_READY;
	}

	/* Stock single 0 -> 5 mmup_sel status-sync switch before RESET_RELEASE (Sol R17-5 #5) */
	rc = vcp_mmup_switch_0_to_5(ctx);
	if (rc != VCP_OK) {
		ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF, 0u);
		ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF, 0u);
		(void)vcp_call_smc(ctx, VCP_SMC_DAPC_CTRL, 0ull, 0ull, 0ull, &r0, &r1);
		ctx->dapc_enabled = false;
		int urc = vcp_p1a_unmap_and_restore_mdp(ctx);
		ctx->state = (urc == VCP_OK) ? VCP_ST_OFF : VCP_ST_QUARANTINED;
		ctx->last_error = rc;
		return rc;
	}

	/* Release VCP reset (SMC 0xc200052c, 3, 1) */
	if (vcp_call_smc(ctx, VCP_SMC_RESET_CTRL, 3ull, 1ull, 0ull, &r0, &r1) != VCP_OK) {
		ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF, 0u);
		ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF, 0u);
		(void)vcp_call_smc(ctx, VCP_SMC_DAPC_CTRL, 0ull, 0ull, 0ull, &r0, &r1);
		ctx->dapc_enabled = false;
		int urc = vcp_p1a_unmap_and_restore_mdp(ctx);
		ctx->state = (urc == VCP_OK) ? VCP_ST_OFF : VCP_ST_QUARANTINED;
		ctx->last_error = VCP_ERR_SMC;
		return VCP_ERR_SMC;
	}
	ctx->reset_released = true;
	ctx->state = VCP_ST_RELEASED;

	/* Bounded single-deadline poll for READY0/READY1 with independent payload verification */
	int rrc = vcp_poll_ready_strict(ctx, ready_timeout_ms);
	if (rrc != VCP_OK) {
		ctx->last_error = rrc;
		return rrc;
	}
	ctx->state = VCP_ST_READY;
	ctx->last_error = VCP_OK;
	return VCP_OK;
}

int
vcp_p1a_stop_and_restore(struct vcp_p1a_ctx *ctx)
{
	if (ctx == NULL) return VCP_ERR_BAD_ARG;
	if (ctx->state == VCP_ST_OFF || ctx->state == VCP_ST_RESTORED ||
	    ctx->state == VCP_ST_HYP_RESTORED_COLD ||
	    ctx->state == VCP_ST_READY_SEEN_AND_STOPPED_COLD) {
		return VCP_OK;
	}
	if (ctx->state == VCP_ST_QUARANTINED) {
		return VCP_ERR_QUARANTINED;
	}

	const struct vcp_hw_ops *ops = &ctx->ops;
	ctx->state = VCP_ST_STOP_REQUESTED;

	if (ctx->reset_released) {
		/* Sol R17-3 §6: halt -> wait GPR 1ec30054==0x34 (~50ms) -> wait STATUS 1ec30070==7 (~500ms) */
		ops->mmio_wr(ops->ctx, VCP_CFGREG_BASE + VCP_CFG_GIPC4_SETCLR_OFF, VCP_GIPC4_HALT_BIT);

		uint64_t t0 = ops->now_us(ops->ctx);
		bool gpr_ok = false;
		for (;;) {
			if (ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_REBOOT_GPR_OFF) == VCP_REBOOT_GPR_OK) {
				gpr_ok = true;
				break;
			}
			if (ops->now_us(ops->ctx) - t0 >= 50000ull) {
				break;
			}
			ops->udelay(ops->ctx, 10u);
		}
		if (!gpr_ok) {
			ctx->state = VCP_ST_QUARANTINED;
			ctx->last_error = VCP_ERR_HALT_TIMEOUT;
			return VCP_ERR_HALT_TIMEOUT;
		}
		ops->udelay(ops->ctx, 10u);

		uint64_t t1 = ops->now_us(ops->ctx);
		bool st_ok = false;
		for (;;) {
			if (ops->mmio_rd(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_STATUS_OFF) == VCP_CORE0_STATUS_HALTED) {
				st_ok = true;
				break;
			}
			if (ops->now_us(ops->ctx) - t1 >= 500000ull) {
				break;
			}
			ops->udelay(ops->ctx, 100u);
		}
		if (!st_ok) {
			ctx->state = VCP_ST_QUARANTINED;
			ctx->last_error = VCP_ERR_HALT_TIMEOUT;
			return VCP_ERR_HALT_TIMEOUT;
		}

		/* Clear shared regs while DAPC still ON, then RESET_SET -> DAPC_OFF */
		ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_IOVA_OFF, 0u);
		ops->mmio_wr(ops->ctx, VCP_CORE0_BASE + VCP_CORE0_SHARE_SPAN_OFF, 0u);

		uint64_t r0 = 0, r1 = 0;
		int64_t sret = ops->smc(ops->ctx, VCP_SMC_RESET_CTRL, 2ull, 1ull, 0ull, &r0, &r1);
		if (sret != 0 || r0 != 0ull) {
			ctx->state = VCP_ST_QUARANTINED;
			ctx->last_error = VCP_ERR_SMC;
			return VCP_ERR_SMC;
		}
		ctx->reset_released = false;
	}

	if (ctx->dapc_enabled) {
		uint64_t r0 = 0, r1 = 0;
		int64_t sret = ops->smc(ops->ctx, VCP_SMC_DAPC_CTRL, 0ull, 0ull, 0ull, &r0, &r1);
		if (sret != 0 || r0 != 0ull) {
			ctx->state = VCP_ST_QUARANTINED;
			ctx->last_error = VCP_ERR_SMC;
			return VCP_ERR_SMC;
		}
		ctx->dapc_enabled = false;
	}
	ctx->state = VCP_ST_QUIESCED;

	/* Only AFTER VCP is confirmed halted + RESET_SET + DAPC_OFF, unmap IOVA & restore bank0! */
	int urc = vcp_p1a_unmap_and_restore_mdp(ctx);
	if (urc != VCP_OK) {
		ctx->state = VCP_ST_QUARANTINED;
		ctx->last_error = urc;
		return urc;
	}
	ctx->state = VCP_ST_RESTORED;
	ctx->last_error = VCP_OK;
	return VCP_OK;
}

bool
vcp_p1a_quiesce_for_return(struct vcp_p1a_ctx *ctx)
{
	if (ctx == NULL) return true;
	/* Sol R17-6 & R17-7: NEVER allow RETURN once any EL2-mutating SMC has been armed! */
	if (ctx->cold_reset_only || ctx->el2_dirty || ctx->el2_pending ||
	    ctx->release_pending ||
	    ctx->state == VCP_ST_HYP_RESTORED_COLD ||
	    ctx->state == VCP_ST_READY_SEEN_AND_STOPPED_COLD ||
	    ctx->state == VCP_ST_QUARANTINED) {
		return false;
	}
	if (ctx->state == VCP_ST_OFF || ctx->state == VCP_ST_SNAPSHOT_RO ||
	    ctx->state == VCP_ST_RESTORED) {
		return true;
	}
	return vcp_p1a_stop_and_restore(ctx) == VCP_OK;
}
