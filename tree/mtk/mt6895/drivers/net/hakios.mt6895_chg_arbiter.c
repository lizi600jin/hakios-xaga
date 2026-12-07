/*
 * hakios_mt6895_chg_arbiter.c -- the decision, with no hardware in it.
 *
 * The executor at the bottom of this file is the only part that talks to a bus,
 * and it talks through struct chg_arb_hal, so the host test can drive the same
 * code with a register array and a fake clock. Everything above it is arithmetic
 * on samples.
 *
 * Numbers, and where they come from:
 *   - 3.0 A / 45.0 C ceiling: phase 1 of the bring-up; POWER.md §5.1 records that
 *     MT6375's buck F_CC field saturates at 3150 mA anyway, so 3.0 A is inside the
 *     converter, not a made-up limit.
 *   - soc_table "0:100 70:90 80:55", CV gates 4350/4430 mV, 20 mV IR compensation,
 *     cold cap 20 % below 15 C, full 100 % / recharge 95 %: xaga_maxcharge v4.2
 *     config.json, i.e. the numbers that measurably beat stock (POWER.md §6.6).
 *   - JEITA band 2150 mA above 48 C: the DT's jeita_fcc_cfg, which is what produced
 *     the 35 % step in the stock envelope.
 * None of these is widened by userland; see chg_arb_user_*.
 */
#include <sys/hakios_mt6895_chg_arbiter.h>

#define CHG_T_MIN_01C   (-200)          /* -20.0 C */
#define CHG_T_MAX_01C   (1000)          /* 100.0 C */
#define CHG_VBAT_MIN_MV (2500)
#define CHG_VBAT_MAX_MV (5000)
#define CHG_IBAT_MIN_MA (-15000)
#define CHG_IBAT_MAX_MA (15000)

static uint32_t
min_u32(uint32_t a, uint32_t b)
{
	return a < b ? a : b;
}

static int32_t
clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
	return v < lo ? lo : (v > hi ? hi : v);
}

void
chg_arb_config_default(struct chg_arb_config *cfg, uint8_t phase)
{
	cfg->hw_cap_ma = phase == 1 ? 3000u : 12000u;
	cfg->up_step_ma = 600u;

	/* Cold to hot. A band can only take current away. */
	cfg->jeita[0].from_01c = -200;  cfg->jeita[0].cap_ma = 0u;
	cfg->jeita[1].from_01c = 0;     cfg->jeita[1].cap_ma = 500u;
	cfg->jeita[2].from_01c = 100;   cfg->jeita[2].cap_ma = 3000u;
	cfg->jeita[3].from_01c = 350;   cfg->jeita[3].cap_ma = 1500u;
	cfg->jeita[4].from_01c = 430;   cfg->jeita[4].cap_ma = 800u;
	cfg->jeita[5].from_01c = 480;   cfg->jeita[5].cap_ma = 0u;

	cfg->cutoff_01c = phase == 1 ? 450 : 480;
	cfg->t_cp_wall_01c = 550;
	cfg->t_cp_soft_01c = 500;
	cfg->t_chg_wall_01c = 600;
	cfg->t_chg_soft_01c = 520;
	cfg->cold_01c = 150;
	cfg->cold_cap_pct = 20u;

	cfg->cv_gate1_mv = 4350u;  cfg->cv_gate1_ma = 1000u;
	cfg->cv_gate2_mv = 4430u;  cfg->cv_gate2_ma = 300u;
	cfg->cv_done_mv = 4460u;
	cfg->ir_comp_mv = 20u;
	cfg->ir_comp_ref_ma = 3000u;

	cfg->soc_tier[0].from_pct = 0;  cfg->soc_tier[0].cap_pct = 100u;
	cfg->soc_tier[1].from_pct = 70; cfg->soc_tier[1].cap_pct = 90u;
	cfg->soc_tier[2].from_pct = 80; cfg->soc_tier[2].cap_pct = 55u;

	cfg->full_cutoff_soc = 100u;
	cfg->recharge_soc = 95u;

	cfg->required_fields = phase == 1
	    ? (uint8_t)((1u << CHG_F_VBAT) | (1u << CHG_F_IBAT) | (1u << CHG_F_SOC) |
		(1u << CHG_F_T_BAT))
	    : (uint8_t)0x3f;

	cfg->stale_derate_ns = 5u * 1000000000ull;
	cfg->stale_suspend_ns = 15u * 1000000000ull;
	cfg->stale_cap_ma = 1000u;

	cfg->fb_limit_ma = 500u;
	cfg->fb_apply_ma = 1000u;
	cfg->fb_cp_off_ma = 200u;
	cfg->fb_cp_off_ns = 200ull * 1000000ull;
	cfg->fb_settle_ns = 100ull * 1000000ull;
	cfg->fb_5v_ns = 2000ull * 1000000ull;
	cfg->fb_vbus_min_mv = 4500;
	cfg->fb_vbus_max_mv = 5500;
}

void
chg_arb_init(struct chg_arb *arb, const struct chg_arb_config *cfg)
{
	size_t i;

	for (i = 0; i < sizeof(*arb); i++) {
		((uint8_t *)arb)[i] = 0;
	}
	arb->cfg = *cfg;
	arb->user_full_soc = 0u;        /* 0 = follow the kernel's cutoff */
	arb->user_temp_wall_01c = 0;
	arb->fb_stage = CHG_FB_IDLE;
}

void
chg_arb_arm(struct chg_arb *arb, uint64_t now_ns)
{
	arb->armed = 1;
	arb->armed_ns = now_ns;
}

static void
note(struct chg_arb *arb, uint8_t field, int sane, uint64_t now_ns)
{
	arb->stamp_ns[field] = now_ns ? now_ns : 1u;
	if (sane) {
		arb->valid_mask |= (uint8_t)(1u << field);
	} else {
		arb->valid_mask &= (uint8_t)~(1u << field);
	}
}

void
chg_arb_note_vbat(struct chg_arb *arb, int32_t mv, uint64_t now_ns)
{
	arb->vbat_mv = mv;
	note(arb, CHG_F_VBAT,
	    mv >= CHG_VBAT_MIN_MV && mv <= CHG_VBAT_MAX_MV, now_ns);
}

void
chg_arb_note_ibat(struct chg_arb *arb, int32_t ma, uint64_t now_ns)
{
	arb->ibat_ma = ma;
	note(arb, CHG_F_IBAT, ma >= CHG_IBAT_MIN_MA && ma <= CHG_IBAT_MAX_MA, now_ns);
}

void
chg_arb_note_soc(struct chg_arb *arb, int32_t pct, uint64_t now_ns)
{
	arb->soc_pct = pct;
	note(arb, CHG_F_SOC, pct >= 0 && pct <= 100, now_ns);
}

void
chg_arb_note_temp(struct chg_arb *arb, uint8_t src, int32_t t_01c, uint64_t now_ns)
{
	static const uint8_t field[CHG_T_SRC_COUNT] = {
		CHG_F_T_BAT, CHG_F_T_CP, CHG_F_T_CHG
	};

	if (src >= CHG_T_SRC_COUNT) {
		return;
	}
	arb->t_01c[src] = t_01c;
	note(arb, field[src], t_01c >= CHG_T_MIN_01C && t_01c <= CHG_T_MAX_01C,
	    now_ns);
}

/* ---- userland ----------------------------------------------------------- */

static void
user_note_clamp(struct chg_arb *arb)
{
	arb->user_clamp_count++;
	arb->events |= CHG_E_USER_CLAMPED;
}

int
chg_arb_user_cap_ma(struct chg_arb *arb, uint32_t ma)
{
	uint32_t ceiling = arb->cfg.hw_cap_ma;

	if (ma == 0u) {
		arb->user_cap_ma = 0u;
		return 0;
	}
	if (ma > ceiling) {
		arb->user_cap_ma = ceiling;
		user_note_clamp(arb);
		return 1;
	}
	arb->user_cap_ma = ma;
	return 0;
}

int
chg_arb_user_full_soc(struct chg_arb *arb, uint32_t pct)
{
	if (pct == 0u || pct > arb->cfg.full_cutoff_soc) {
		arb->user_full_soc = arb->cfg.full_cutoff_soc;
		user_note_clamp(arb);
		return 1;
	}
	arb->user_full_soc = pct;
	return 0;
}

#define CHG_T_WALL_MIN_01C 50           /* 5.0 C: anything lower is not a wall */

int
chg_arb_user_temp_wall(struct chg_arb *arb, int32_t t_01c)
{
	int32_t wall = arb->cfg.cutoff_01c;

	/* A wall below 5 C is not a tighter limit, it is a typo: it would hold the
	   cell in the cold band forever and look like a hardware fault. 0 clears. */
	if (t_01c == 0) {
		arb->user_temp_wall_01c = wall;
		return 0;
	}
	if (t_01c > wall || t_01c < CHG_T_WALL_MIN_01C) {
		arb->user_temp_wall_01c =
		    t_01c > wall ? wall : CHG_T_WALL_MIN_01C;
		user_note_clamp(arb);
		return 1;
	}
	arb->user_temp_wall_01c = t_01c;
	return 0;
}

void
chg_arb_sync_hw_ma(struct chg_arb *arb, uint32_t ma)
{
	/* What the buck is already doing, read back from the part rather than assumed.
	   Without this the first DOWN_ONLY write after boot is compared against zero
	   and a genuine 2 A -> 1 A reduction looks like an increase. */
	arb->hw_ma = ma;
}

/* ---- the envelope ------------------------------------------------------- */

static uint64_t
field_age(struct chg_arb *arb, uint8_t field, uint64_t now_ns)
{
	uint64_t base = arb->stamp_ns[field];

	if (base == 0u) {
		base = arb->armed_ns;
	}
	return now_ns > base ? now_ns - base : 0u;
}

static uint32_t
jeita_cap(struct chg_arb *arb, int32_t t_01c, uint32_t *reasons)
{
	uint32_t cap = arb->cfg.hw_cap_ma;
	uint8_t i;
	uint8_t hit = 0;

	for (i = 0; i < (uint8_t)(sizeof(arb->cfg.jeita) / sizeof(arb->cfg.jeita[0]));
	    i++) {
		if (t_01c >= arb->cfg.jeita[i].from_01c) {
			cap = arb->cfg.jeita[i].cap_ma;
			hit = 1;
		}
	}
	if (hit && cap < arb->cfg.hw_cap_ma) {
		*reasons |= CHG_R_JEITA;
	}
	if (t_01c < arb->cfg.cold_01c) {
		uint32_t cold = arb->cfg.hw_cap_ma * arb->cfg.cold_cap_pct / 100u;

		if (cold < cap) {
			cap = cold;
			*reasons |= CHG_R_COLD;
		}
	}
	return cap;
}

static uint32_t
thermal_cap(struct chg_arb *arb, uint8_t src, uint8_t field, int32_t wall_01c,
    int32_t soft_01c, uint32_t in, uint32_t *reasons, uint32_t tag)
{
	if (!(arb->valid_mask & (uint8_t)(1u << field))) {
		return in;
	}
	if (arb->t_01c[src] >= wall_01c) {
		*reasons |= tag | CHG_R_SUSPEND;
		return 0u;
	}
	if (arb->t_01c[src] >= soft_01c) {
		*reasons |= tag;
		return min_u32(in, in / 2u);
	}
	return in;
}

void
chg_arb_tick(struct chg_arb *arb, uint64_t now_ns, struct chg_arb_out *out)
{
	const struct chg_arb_config *cfg = &arb->cfg;
	uint32_t env = cfg->hw_cap_ma;
	uint32_t reasons = CHG_R_HW_CAP;
	uint32_t max_age_field = 0u;
	uint64_t max_age = 0u;
	int32_t cell_mv;
	int32_t comp_mv;
	int32_t t_bat = arb->t_01c[CHG_T_BAT];
	int uptodate;
	uint8_t i;

	if (!arb->armed) {
		chg_arb_arm(arb, now_ns);
	}

	/* Freshness first: an old sample cannot be improved by arithmetic. Only the
	   fields this phase is required to have are counted; a source that is not wired
	   yet must say so in the config rather than be silently assumed healthy. */
	for (i = 0; i < CHG_F_COUNT; i++) {
		uint64_t age;

		if (!(cfg->required_fields & (1u << i))) {
			continue;
		}
		age = field_age(arb, i, now_ns);
		if (age > max_age) {
			max_age = age;
			max_age_field = i;
		}
	}
	(void)max_age_field;

	/* A field that was written with a value outside its window is a fault, not a
	   reading. Never-written fields show up as age, not as a fault. */
	uptodate = 1;
	for (i = 0; i < CHG_F_COUNT; i++) {
		if (arb->stamp_ns[i] != 0u && !(arb->valid_mask & (uint8_t)(1u << i))) {
			/* A source that answered with garbage is a fault whether or not
			   this phase requires it: ignoring it would be trusting it. */
			uptodate = 0;
		}
	}
	if (!uptodate) {
		reasons |= CHG_R_TEMP_FAULT | CHG_R_SUSPEND;
		arb->events |= CHG_E_TEMP_FAULT;
		env = 0u;
	}

	/* Cell temperature: the JEITA table and the hard cutoff. */
	if (uptodate && (arb->valid_mask & (1u << CHG_F_T_BAT))) {
		env = min_u32(env, jeita_cap(arb, t_bat, &reasons));
	}

	/* Hotter than the cutoff, or a user wall tighter than it. */
	if (uptodate) {
		int32_t wall = cfg->cutoff_01c;

		if (arb->user_temp_wall_01c != 0 && arb->user_temp_wall_01c < wall) {
			wall = arb->user_temp_wall_01c;
		}
		if ((arb->valid_mask & (1u << CHG_F_T_BAT)) && t_bat >= wall) {
			env = 0u;
			reasons |= CHG_R_JEITA | CHG_R_SUSPEND;
		}
	}

	/* The two non-cell sources can only take current away as well. */
	env = thermal_cap(arb, CHG_T_CP, CHG_F_T_CP, cfg->t_cp_wall_01c,
	    cfg->t_cp_soft_01c, env, &reasons, CHG_R_TEMP_CP);
	env = thermal_cap(arb, CHG_T_CHG, CHG_F_T_CHG, cfg->t_chg_wall_01c,
	    cfg->t_chg_soft_01c, env, &reasons, CHG_R_TEMP_CHG);

	/* Cell voltage, with the IR drop taken back out so a 3 A charge is not read as
	   having reached CV at 4.35 V when the cell is still at 4.33 V. */
	comp_mv = 0;
	if (arb->vbat_mv > 0 && cfg->ir_comp_ref_ma > 0u) {
		int32_t ibat = clamp_i32(arb->ibat_ma, 0, (int32_t)cfg->ir_comp_ref_ma);

		comp_mv = (int32_t)((uint32_t)cfg->ir_comp_mv *
		    (uint32_t)ibat / cfg->ir_comp_ref_ma);
	}
	cell_mv = arb->vbat_mv - comp_mv;
	if (uptodate && (arb->valid_mask & (1u << CHG_F_VBAT))) {
		if (cell_mv >= (int32_t)cfg->cv_done_mv) {
			env = 0u;
			reasons |= CHG_R_CV | CHG_R_SUSPEND;
		} else if (cell_mv >= (int32_t)cfg->cv_gate2_mv) {
			env = min_u32(env, cfg->cv_gate2_ma);
			reasons |= CHG_R_CV;
		} else if (cell_mv >= (int32_t)cfg->cv_gate1_mv) {
			env = min_u32(env, cfg->cv_gate1_ma);
			reasons |= CHG_R_CV;
		}
	}

	/* SOC tiers, as a percentage of the phase ceiling rather than of the present
	   envelope: a cold battery at 85 % must still obey both limits. */
	if (uptodate && (arb->valid_mask & (1u << CHG_F_SOC))) {
		for (i = 0; i < (uint8_t)(sizeof(cfg->soc_tier) / sizeof(cfg->soc_tier[0]));
		    i++) {
			if ((uint32_t)arb->soc_pct >= cfg->soc_tier[i].from_pct) {
				uint32_t cap = cfg->hw_cap_ma *
				    cfg->soc_tier[i].cap_pct / 100u;

				if (cap < env) {
					env = cap;
					reasons |= CHG_R_SOC_TIER;
				}
			}
		}
	}

	/* Full, with hysteresis: 100 % cuts the input, 95 % and below allows it back. */
	{
		uint32_t cutoff = cfg->full_cutoff_soc;

		if (arb->user_full_soc != 0u && arb->user_full_soc < cutoff) {
			cutoff = arb->user_full_soc;
		}
		if (uptodate && (arb->valid_mask & (1u << CHG_F_SOC))) {
			if ((uint32_t)arb->soc_pct >= cutoff && !arb->full_latched) {
				arb->full_latched = 1;
				arb->events |= CHG_E_FULL;
			}
			if (arb->full_latched &&
			    (uint32_t)arb->soc_pct <= cfg->recharge_soc) {
				arb->full_latched = 0;
				arb->events |= CHG_E_RECHARGE;
			}
			if (arb->full_latched) {
				env = 0u;
				reasons |= CHG_R_FULL | CHG_R_SUSPEND;
			}
		}
	}

	/* Userland can only take current away. */
	if (arb->user_cap_ma != 0u && arb->user_cap_ma < env) {
		env = arb->user_cap_ma;
		reasons |= CHG_R_USER_CAP;
	}

	/* Stale telemetry: 5 s derates, 15 s suspends. */
	if (max_age >= cfg->stale_suspend_ns) {
		env = 0u;
		reasons |= CHG_R_STALE_HARD | CHG_R_SUSPEND;
		arb->events |= CHG_E_STALE_HARD;
	} else if (max_age >= cfg->stale_derate_ns) {
		if (env > cfg->stale_cap_ma) {
			env = cfg->stale_cap_ma;
		}
		reasons |= CHG_R_STALE_SOFT;
		arb->events |= CHG_E_STALE_SOFT;
	}

	/* The ramp. Rising is paced, falling is not: a battery that is too hot or too
	   full must not wait 600 mA at a time. */
	if (env <= arb->applied_ma) {
		arb->applied_ma = env;
	} else {
		uint32_t next = arb->applied_ma + cfg->up_step_ma;

		arb->applied_ma = next < env ? next : env;
		if (arb->applied_ma < env) {
			reasons |= CHG_R_RAMP;
		}
	}

	if (env == 0u) {
		arb->applied_ma = 0u;
		arb->suspended = 1;
		reasons |= CHG_R_SUSPEND;
	} else {
		arb->suspended = 0;
	}

	/* A cell that is too hot, or telemetry that is gone, is a reason to leave the
	   high-voltage path rather than merely to stop charging on it. */
	/* Leaving 9 V is not only about the cell. A pump or a charger at its wall is
	   just as much a reason to drop the high-voltage path, and those two only ever
	   set CHG_R_TEMP_CP / CHG_R_TEMP_CHG together with CHG_R_SUSPEND. */
	if ((reasons & (CHG_R_TEMP_FAULT | CHG_R_STALE_HARD)) ||
	    ((reasons & (CHG_R_TEMP_CP | CHG_R_TEMP_CHG)) && (reasons & CHG_R_SUSPEND)) ||
	    ((reasons & CHG_R_JEITA) && t_bat >= cfg->cutoff_01c &&
		(arb->valid_mask & (1u << CHG_F_T_BAT)) && !(reasons & CHG_R_FULL))) {
		chg_arb_fallback_enter(arb, now_ns);
	}

	out->envelope_ma = env;
	out->target_ma = arb->applied_ma;
	out->hw_cap_ma = cfg->hw_cap_ma;
	out->reasons = reasons;
	out->events = arb->events;
	out->suspend = arb->suspended;
	out->fallback = arb->fb_requested;
	out->t_bat_01c = t_bat;
	out->cell_mv = cell_mv;
}

uint32_t
chg_arb_take_events(struct chg_arb *arb)
{
	uint32_t events = arb->events;

	arb->events = 0u;
	return events;
}

/* ---- MT6375 CCC encoding ------------------------------------------------ */

void
chg_ccc_calib_default(struct chg_ccc_calib *cal)
{
	cal->base_ma = 0u;
	cal->step_ma = 50u;
	cal->max_code = 63u;
	cal->min_ma = 300u;
}

uint32_t
chg_ccc_code(uint32_t ma, const struct chg_ccc_calib *cal, uint32_t *applied_ma)
{
	uint32_t code;

	if (ma == 0u || cal->step_ma == 0u) {
		*applied_ma = 0u;
		return 0u;
	}
	if (ma < cal->min_ma) {
		ma = cal->min_ma;       /* 300 mA is the bottom of the field */
	}
	if (ma <= cal->base_ma) {
		*applied_ma = cal->base_ma;
		return 0u;
	}
	code = (ma - cal->base_ma) / cal->step_ma;
	if (code > cal->max_code) {
		code = cal->max_code;
	}
	*applied_ma = cal->base_ma + code * cal->step_ma;
	return code;
}

/* ---- 5 V fallback ------------------------------------------------------- */

void
chg_arb_fallback_enter(struct chg_arb *arb, uint64_t now_ns)
{
	if (arb->fb_stage != CHG_FB_IDLE && arb->fb_requested) {
		return;                 /* already on the way down; do not restart */
	}
	arb->fb_requested = 1;
	arb->fb_stage = CHG_FB_CP_OFF;
	arb->fb_since_ns = now_ns;
	arb->events |= CHG_E_FALLBACK;
}

void
chg_arb_fallback_leave(struct chg_arb *arb)
{
	arb->fb_requested = 0;
	arb->fb_stage = CHG_FB_IDLE;
	arb->fb_since_ns = 0u;
}

void
chg_arb_fallback_poll(struct chg_arb *arb, uint64_t now_ns,
    const struct chg_arb_fb_in *in, struct chg_arb_fb_out *out)
{
	const struct chg_arb_config *cfg = &arb->cfg;
	uint64_t elapsed = now_ns > arb->fb_since_ns ?
	    now_ns - arb->fb_since_ns : 0u;

	out->stage = arb->fb_stage;
	out->action = CHG_FB_ACT_NONE;
	out->done = 0;
	out->failed = 0;

	switch (arb->fb_stage) {
	case CHG_FB_CP_OFF:
		out->action = CHG_FB_ACT_CP_OFF;
		/* A pump that is off reads 0 mA, and phase 1 never starts one at all, so
		   cp_ma == 0 is the normal case here, not an absent sample. A small
		   negative reading is the current ADC's zero offset and means the same
		   thing; treating it as "not yet off" is how a fallback times out on a
		   pump that stopped immediately. */
		if (in->cp_ma >= -50 && in->cp_ma <= (int32_t)cfg->fb_cp_off_ma &&
		    elapsed >= cfg->fb_cp_off_ns) {
			arb->fb_stage = CHG_FB_LIMIT;
			arb->fb_since_ns = now_ns;
		} else if (elapsed >= cfg->fb_settle_ns * 10u) {
			arb->fb_stage = CHG_FB_FAILED;   /* pump will not stop */
			arb->fb_since_ns = now_ns;
		}
		break;
	case CHG_FB_LIMIT:
		out->action = CHG_FB_ACT_LIMIT;
		if (elapsed >= cfg->fb_settle_ns) {
			arb->fb_stage = CHG_FB_5V;
			arb->fb_since_ns = now_ns;
		}
		break;
	case CHG_FB_5V:
		out->action = CHG_FB_ACT_5V;
		if (in->vbus_mv >= cfg->fb_vbus_min_mv &&
		    in->vbus_mv <= cfg->fb_vbus_max_mv) {
			arb->fb_stage = CHG_FB_HOLD;
			arb->fb_since_ns = now_ns;
		} else if (elapsed >= cfg->fb_5v_ns) {
			arb->fb_stage = CHG_FB_FAILED;   /* contract never moved */
			arb->fb_since_ns = now_ns;
		}
		break;
	case CHG_FB_HOLD:
		out->action = CHG_FB_ACT_HOLD;
		out->done = 1;
		break;
	case CHG_FB_FAILED:
		out->action = CHG_FB_ACT_SUSPEND;
		out->failed = 1;
		break;
	default:
		break;
	}
	out->stage = arb->fb_stage;
}

/* ---- executor ----------------------------------------------------------- */
/* Every write goes through chg_ctrl. In READONLY nothing is written at all; in
   DOWN_ONLY a target above what is already on the wire is refused, and so is
   clearing a suspend, because both are increases. */
int
chg_arb_execute(struct chg_arb *arb, struct chg_arb_hal *hal,
    const struct chg_arb_out *out, uint8_t chg_ctrl, struct chg_arb_report *rep)
{
	int gated = 0;

	rep->written_ma = 0u;
	rep->written_mask = 0u;
	rep->gated = 0;
	rep->readback_mismatch = 0;
	hal->readback_mismatch = 0;
	hal->rejected = 0u;

	if (chg_ctrl > CHG_CTRL_FULL) {
		chg_ctrl = CHG_CTRL_READONLY;
	}

	/* Suspend first: cutting the input is always allowed to happen. */
	if (out->suspend) {
		if (chg_ctrl == CHG_CTRL_READONLY || hal->set_input_suspend == NULL) {
			hal->rejected++;
			gated = 1;
		} else {
			(void)hal->set_input_suspend(hal->ctx, 1);
			hal->written++;
			rep->written_mask |= CHG_ARB_W_SUSPEND;
			arb->hw_suspended = 1;
		}
	} else if (arb->hw_suspended) {
		/* Re-enabling the input is an increase; only chg_ctrl=2 may do it. */
		if (chg_ctrl != CHG_CTRL_FULL || hal->set_input_suspend == NULL) {
			hal->rejected++;
			gated = 1;
		} else {
			(void)hal->set_input_suspend(hal->ctx, 0);
			hal->written++;
			rep->written_mask |= CHG_ARB_W_SUSPEND;
			arb->hw_suspended = 0;
		}
	}

	if (!out->suspend) {
		if (chg_ctrl == CHG_CTRL_READONLY || hal->set_ccc_ma == NULL) {
			hal->rejected++;
			gated = 1;
		} else if (chg_ctrl == CHG_CTRL_DOWN_ONLY &&
		    out->target_ma > arb->hw_ma) {
			hal->rejected++;
			gated = 1;
		} else {
			int error = hal->set_ccc_ma(hal->ctx, out->target_ma);

			hal->written++;
			rep->written_mask |= CHG_ARB_W_CCC;
			rep->written_ma = out->target_ma;
			arb->hw_ma = out->target_ma;
			if (error != 0) {
				arb->events |= CHG_E_READBACK;
				hal->readback_mismatch = 1;
				rep->readback_mismatch = 1;
			}
		}
	} else {
		arb->hw_ma = 0u;
	}

	rep->gated = gated;
	rep->readback_mismatch = hal->readback_mismatch;
	return gated ? 1 : 0;
}
