/*
 * hakios_mt6895_chg_arbiter.h -- what current xaga is allowed to charge at.
 *
 * The arbiter is the only place in HakiOS that decides a charge current. It owns
 * no hardware: it takes telemetry, returns a decision, and an executor writes it
 * to MT6375 / the charge pump / the TCPC. That split is why the whole thing can be
 * run and faulted on a host with no phone attached.
 *
 * docs/POWER.md §5.3 is the contract this implements: the kernel decides the
 * envelope from the board's JEITA table, the three temperature sources, the cell
 * voltage and telemetry freshness; userland may only tighten it. Nothing here can
 * be widened by a userland request, and no single source can raise the result:
 *
 *     I_eff = min(I_jeita, I_thermal, I_cv, I_hw_cap, I_user_cap, I_soc_tier)
 *
 * Two rules that are functional rather than cosmetic:
 *
 *   1. Ramp up slowly, drop immediately. A rising request is limited to up_step_ma
 *      per tick, because an adapter that is asked to jump from 0.6 A to 3 A pulls
 *      its VBUS down and the phone renegotiates into a worse contract. A falling
 *      request, an over-temperature, a full battery and a suspend are applied on
 *      the same tick they are decided -- no ramp, no debounce.
 *
 *   2. Telemetry that is not fresh is telemetry that is wrong. A sample older than
 *      stale_derate_ns caps the current; one older than stale_suspend_ns suspends
 *      the input. The 5s/15s pair is the same shape POWER.md already uses for the
 *      sysctl view (which goes ETIMEDOUT at 30s), tightened for the control path.
 *
 * Phase 1 is deliberately narrow: one buck (MT6375), no charge pump, 3.0 A ceiling
 * and a 45.0 °C cell cutoff. The xaga_maxcharge numbers (14 A, 49.5 °C wall,
 * 51.5 °C floor) were tuned against a mature Android driver that had already
 * negotiated PD/PPS and was driving two pumps; adopting them on the first XNU
 * bring-up would mean the safety boundary is a table nobody has tested. Phase 2
 * raises the ceiling only after phase 1 has been observed on the phone.
 */
#ifndef HAKIOS_MT6895_CHG_ARBITER_H
#define HAKIOS_MT6895_CHG_ARBITER_H

#include <stdint.h>
#include <stddef.h>

/* ---- temperatures, in tenths of a degree Celsius ------------------------- */
enum {
	CHG_T_BAT = 0,          /* bq28z610 cell temperature, I2C-7 0x55 */
	CHG_T_CP,               /* charge pump die temperature, sc8561 pair */
	CHG_T_CHG,              /* MT6375 / charger_therm zone */
	CHG_T_SRC_COUNT
};

/* ---- telemetry fields, each with its own timestamp ---------------------- */
enum {
	CHG_F_VBAT = 0,
	CHG_F_IBAT,
	CHG_F_SOC,
	CHG_F_T_BAT,
	CHG_F_T_CP,
	CHG_F_T_CHG,
	CHG_F_COUNT
};

/* ---- why the result is what it is -------------------------------------- */
enum {
	CHG_R_HW_CAP     = 1u << 0,     /* phase ceiling */
	CHG_R_JEITA      = 1u << 1,     /* cell temperature band */
	CHG_R_TEMP_CP    = 1u << 2,
	CHG_R_TEMP_CHG   = 1u << 3,
	CHG_R_COLD       = 1u << 4,     /* below cold_01c */
	CHG_R_CV         = 1u << 5,     /* cell voltage gate */
	CHG_R_SOC_TIER   = 1u << 6,     /* xaga_maxcharge soc_table */
	CHG_R_USER_CAP   = 1u << 7,
	CHG_R_FULL       = 1u << 8,     /* full cutoff, hysteresis holds it */
	CHG_R_STALE_SOFT = 1u << 9,
	CHG_R_STALE_HARD = 1u << 10,
	CHG_R_TEMP_FAULT = 1u << 11,    /* a source read failed or is out of range */
	CHG_R_RAMP       = 1u << 12,    /* the result is the ramp, not the envelope */
	CHG_R_SUSPEND    = 1u << 13
};

/* ---- events worth a line in the log, once per transition --------------- */
enum {
	CHG_E_USER_CLAMPED = 1u << 0,   /* userland asked to widen, was clamped */
	CHG_E_STALE_SOFT   = 1u << 1,
	CHG_E_STALE_HARD   = 1u << 2,
	CHG_E_TEMP_FAULT   = 1u << 3,
	CHG_E_FULL         = 1u << 4,
	CHG_E_RECHARGE     = 1u << 5,
	CHG_E_FALLBACK     = 1u << 6,
	CHG_E_READBACK     = 1u << 7
};

struct chg_arb_config {
	uint32_t hw_cap_ma;             /* phase ceiling: 3000 in phase 1 */
	uint32_t up_step_ma;            /* per tick, 500-700 per the plan */

	/* JEITA bands, cell temperature, { lower bound in 0.1 C, cap }. A band caps
	   only: a colder band never raises what a hotter band already took. */
	struct {
		int32_t  from_01c;
		uint32_t cap_ma;
	} jeita[6];

	int32_t  cutoff_01c;            /* cell cutoff, phase 1 45.0 C */
	int32_t  t_cp_wall_01c;
	int32_t  t_cp_soft_01c;
	int32_t  t_chg_wall_01c;
	int32_t  t_chg_soft_01c;
	int32_t  cold_01c;
	uint32_t cold_cap_pct;

	uint32_t cv_gate1_mv, cv_gate1_ma;
	uint32_t cv_gate2_mv, cv_gate2_ma;
	uint32_t cv_done_mv;
	uint32_t ir_comp_mv;            /* deducted at ir_comp_ref_ma */
	uint32_t ir_comp_ref_ma;

	/* soc_table from xaga_maxcharge v4.2: 0:100 70:90 80:55 */
	struct {
		uint32_t from_pct;
		uint32_t cap_pct;
	} soc_tier[3];

	uint32_t full_cutoff_soc;
	uint32_t recharge_soc;

	/* Which samples this phase actually has. Phase 1 has no path to the two
	   non-cell thermal zones yet (there is no thermal-zone driver in this tree),
	   so demanding them would derate a healthy phone to 1 A forever. Phase 2 has
	   the pump and must require all three. VBAT/IBAT/SOC are always required and
	   are not listed here. */
	uint8_t  required_fields;

	uint64_t stale_derate_ns;
	uint64_t stale_suspend_ns;
	uint32_t stale_cap_ma;

	uint32_t fb_limit_ma;           /* ICHG/AICR ceiling inside the 5V fallback */
	uint32_t fb_apply_ma;           /* current used once 5V is confirmed */
	uint32_t fb_cp_off_ma;          /* "pump is off" threshold, 200 mA */
	uint64_t fb_cp_off_ns;
	uint64_t fb_settle_ns;
	uint64_t fb_5v_ns;
	int32_t  fb_vbus_min_mv;
	int32_t  fb_vbus_max_mv;
};

struct chg_arb {
	struct chg_arb_config cfg;

	int32_t  vbat_mv, ibat_ma, soc_pct;
	int32_t  t_01c[CHG_T_SRC_COUNT];
	uint64_t stamp_ns[CHG_F_COUNT];
	uint8_t  valid_mask;            /* CHG_F_* bits that hold a sane value */

	int      armed;
	uint64_t armed_ns;

	uint32_t user_cap_ma;           /* 0 = no user cap */
	uint32_t user_full_soc;
	int32_t  user_temp_wall_01c;
	uint32_t user_clamp_count;

	uint32_t applied_ma;            /* the decision, after the ramp */
	uint32_t hw_ma;                 /* what the executor last actually wrote */
	int      hw_suspended;
	int      suspended;
	uint8_t  full_latched;          /* full cutoff held until recharge_soc */

	uint8_t  fb_stage;
	uint64_t fb_since_ns;
	uint8_t  fb_requested;

	uint32_t events;                /* sticky, cleared by chg_arb_take_events */
};

struct chg_arb_out {
	uint32_t target_ma;             /* the decision, already ramped */
	uint32_t envelope_ma;           /* the min() before the ramp */
	uint32_t hw_cap_ma;             /* the phase ceiling that was in force */
	uint32_t reasons;
	uint32_t events;
	int      suspend;
	uint8_t  fallback;              /* 1 = the 5V path has been entered */
	int32_t  t_bat_01c;
	int32_t  cell_mv;               /* vbat after IR compensation */
};

/* ---- lifecycle ---------------------------------------------------------- */

void chg_arb_config_default(struct chg_arb_config *cfg, uint8_t phase);
void chg_arb_init(struct chg_arb *arb, const struct chg_arb_config *cfg);

/* The reference point for freshness. A field that has never been written is as
   old as the arm, not as old as the epoch, so booting does not look like a fault. */
void chg_arb_arm(struct chg_arb *arb, uint64_t now_ns);

/* What the part is already delivering, read back from MT6375 before the first
   write. DOWN_ONLY compares against this, so a real 2 A -> 1 A reduction is not
   mistaken for an increase just because hw_ma started at zero. */
void chg_arb_sync_hw_ma(struct chg_arb *arb, uint32_t ma);

/* ---- telemetry ---------------------------------------------------------- */
/* Each setter validates its value. Out of range is recorded as a fault, not as a
   number: a charger that trusts a 327.6 C readback is a charger that stops. */
void chg_arb_note_vbat(struct chg_arb *arb, int32_t mv, uint64_t now_ns);
void chg_arb_note_ibat(struct chg_arb *arb, int32_t ma, uint64_t now_ns);
void chg_arb_note_soc(struct chg_arb *arb, int32_t pct, uint64_t now_ns);
void chg_arb_note_temp(struct chg_arb *arb, uint8_t src, int32_t t_01c,
    uint64_t now_ns);

/* ---- userland: tighten only -------------------------------------------- */
/* Returns 1 when the request was clamped, 0 when it was accepted as given. All
   three are stored as-is and re-clamped every tick, so a config reload cannot
   widen anything either. */
int chg_arb_user_cap_ma(struct chg_arb *arb, uint32_t ma);
int chg_arb_user_full_soc(struct chg_arb *arb, uint32_t pct);
int chg_arb_user_temp_wall(struct chg_arb *arb, int32_t t_01c);

/* ---- the decision ------------------------------------------------------ */
/* Pure: no hardware, no clock, no allocation. Same inputs, same output. */
void chg_arb_tick(struct chg_arb *arb, uint64_t now_ns, struct chg_arb_out *out);
uint32_t chg_arb_take_events(struct chg_arb *arb);

/* ---- 5 V fallback, four steps ------------------------------------------ */
enum {
	CHG_FB_IDLE = 0,
	CHG_FB_CP_OFF,          /* 1: pump off, wait I_cp < fb_cp_off_ma */
	CHG_FB_LIMIT,           /* 2: ICHG/AICR <= fb_limit_ma */
	CHG_FB_5V,              /* 3: fixed 5 V PDO, verify VBUS window */
	CHG_FB_HOLD,            /* 4: fallback current, or suspend */
	CHG_FB_FAILED
};

enum {
	CHG_FB_ACT_NONE = 0,
	CHG_FB_ACT_CP_OFF,      /* executor: set_cp_enable(0) */
	CHG_FB_ACT_LIMIT,       /* executor: set_ccc(<= fb_limit_ma) + AICR */
	CHG_FB_ACT_5V,          /* executor: request fixed 5 V PDO */
	CHG_FB_ACT_HOLD,        /* executor: hold fb_apply_ma or suspend */
	CHG_FB_ACT_SUSPEND      /* executor: input_suspend = 1 */
};

struct chg_arb_fb_in {
	int32_t cp_ma;
	int32_t vbus_mv;
};

struct chg_arb_fb_out {
	uint8_t stage;
	uint8_t action;
	uint8_t done;
	uint8_t failed;
};

/* Trigger is sticky until the caller clears it: a fallback that gives up must not
   silently re-enter 9 V with the pump still on. */
void chg_arb_fallback_enter(struct chg_arb *arb, uint64_t now_ns);
void chg_arb_fallback_leave(struct chg_arb *arb);
void chg_arb_fallback_poll(struct chg_arb *arb, uint64_t now_ns,
    const struct chg_arb_fb_in *in, struct chg_arb_fb_out *out);

/* ---- executor ----------------------------------------------------------- */
/* chg_ctrl gates every write, and the default is 0 = read-only:
 *   0  no writes at all, the decision is computed and reported;
 *   1  writes that only lower the current, plus input_suspend -- what the first
 *      on-device run is allowed to do;
 *   2  the full loop.
 * That default exists because a wrong CCC write on an untested bus is not a
 * recoverable mistake: the buck is the only thing between an 11 A feed and the
 * cell. */
enum {
	CHG_CTRL_READONLY = 0,
	CHG_CTRL_DOWN_ONLY = 1,
	CHG_CTRL_FULL = 2,
	/*
	 * A bounded bench experiment, not a mode: raise the PMU's AICR for a few seconds and put
	 * it back. It answers one question -- does the input ceiling move the gauge's current --
	 * and it is deliberately outside the executor, so a fast start elsewhere cannot pick it up.
	 */
	CHG_CTRL_AICR_TRIAL = 3
};

struct chg_arb_hal {
	int (*set_ccc_ma)(void *ctx, uint32_t ma);      /* 0 when written and read back */
	int (*set_input_suspend)(void *ctx, int on);
	int (*set_cp_enable)(void *ctx, int on);
	int (*set_ichg_limit_ma)(void *ctx, uint32_t ma);
	int (*set_aicr_ma)(void *ctx, uint32_t ma);
	int (*request_fixed_5v)(void *ctx);
	void *ctx;
	uint32_t written;               /* count of setters that were called */
	uint32_t rejected;              /* refused by chg_ctrl */
	int      readback_mismatch;     /* last write did not read back */
};

struct chg_arb_report {
	uint32_t written_ma;
	uint32_t written_mask;          /* which of the setters ran */
	int      gated;                 /* 1 = chg_ctrl refused something */
	int      readback_mismatch;
};

enum {
	CHG_ARB_W_CCC = 1u << 0,
	CHG_ARB_W_SUSPEND = 1u << 1,
	CHG_ARB_W_CP = 1u << 2,
	CHG_ARB_W_ICHG = 1u << 3,
	CHG_ARB_W_AICR = 1u << 4,
	CHG_ARB_W_5V = 1u << 5
};

/* ---- MT6375 CCC encoding ------------------------------------------------ */
/* POWER.md §5.1: the buck's own F_CC field tops out at 3150 mA, and that is why
 * asking constant_charge_current_max for 8 A reads back 3150 mA while the real
 * current reaches 11.7 A -- above that the charge pump is doing the work, not this
 * field. 3150 / 63 gives a 50 mA step over six bits, which is the encoding used
 * here. The step and the base are calibration, not fact: docs/CHARGE-C1.md step 3
 * sweeps the field on the phone and rewrites them if the sweep disagrees.
 *
 * Rounding is downward on purpose. Asking for 3051 mA must not set 3100. */
struct chg_ccc_calib {
	uint32_t base_ma;
	uint32_t step_ma;
	uint32_t max_code;
	uint32_t min_ma;                /* below this, the charger cannot do it */
};

void chg_ccc_calib_default(struct chg_ccc_calib *cal);
/* Returns the field code and writes back what the field will actually deliver.
   Zero mA means "charge off" and returns code 0. */
uint32_t chg_ccc_code(uint32_t ma, const struct chg_ccc_calib *cal,
    uint32_t *applied_ma);

/* Two documents worth reading before changing a constant here:
 * docs/CHARGE-C1.md -- register list, chg_ctrl gating, on-device run order;
 * docs/POWER.md §5/§6  -- the probe semantics and the stock envelope to match. */
int chg_arb_execute(struct chg_arb *arb, struct chg_arb_hal *hal,
    const struct chg_arb_out *out, uint8_t chg_ctrl, struct chg_arb_report *rep);

#endif /* HAKIOS_MT6895_CHG_ARBITER_H */
