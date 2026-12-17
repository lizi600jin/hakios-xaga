#include "hakios.mt6895_pm_suspend.h"
#include "hakios.mt6895_pm_s2idle.h"
#include <string.h>

void hakios_mt6895_pm_init(hakios_pm_ctx_t *pm, uint32_t wake_mask) {
    if (!pm) return;
    memset(pm, 0, sizeof(*pm));
    pm->state = HAKIOS_PM_AWAKE;
    pm->wake_mask = wake_mask & HAKIOS_WAKE_ALLOWED_MASK;
}

hakios_pm_rc_t hakios_mt6895_pm_enter_suspend(hakios_pm_ctx_t *pm, const hakios_pm_ops_t *ops, bool deep_powerdown) {
    if (!pm || !ops || !ops->quiesce_fn || !ops->resume_fn) return HAKIOS_PM_ERR_BAD_STATE;
    if (pm->state != HAKIOS_PM_AWAKE) return HAKIOS_PM_ERR_BAD_STATE;
    if ((pm->wake_mask & HAKIOS_WAKE_ALLOWED_MASK) == 0U) { pm->abort_count++; return HAKIOS_PM_ERR_NO_WAKE_SRC; }
    if (pm->vcp_active) { pm->abort_count++; return HAKIOS_PM_ERR_BUSY_VCP; }
    if (pm->usb_cdc_active) { pm->abort_count++; return HAKIOS_PM_ERR_BUSY_USB_CDC; }
    pm->state = HAKIOS_PM_QUIESCING;
    for (int i = 0; i < HAKIOS_PM_DEV_COUNT; i++) {
        if (!ops->quiesce_fn((hakios_pm_dev_id_t)i, ops->ctx)) {
            for (int j = i - 1; j >= 0; j--) {
                ops->resume_fn((hakios_pm_dev_id_t)j, ops->ctx);
                pm->dev_suspended[j] = false;
            }
            pm->state = HAKIOS_PM_AWAKE; pm->abort_count++;
            return HAKIOS_PM_ERR_DEV_FAIL;
        }
        pm->dev_suspended[i] = true;
    }
    pm->psci_power_state = deep_powerdown ? PSCI_POWER_STATE_POWERDOWN : PSCI_POWER_STATE_STANDBY;
    pm->state = HAKIOS_PM_SUSPENDED;
    pm->suspend_count++;
    return HAKIOS_PM_OK;
}

hakios_pm_rc_t hakios_mt6895_pm_resume(hakios_pm_ctx_t *pm, const hakios_pm_ops_t *ops, uint32_t wake_reason) {
    if (!pm || !ops || !ops->resume_fn) return HAKIOS_PM_ERR_BAD_STATE;
    if (pm->state != HAKIOS_PM_SUSPENDED) return HAKIOS_PM_ERR_BAD_STATE;
    if ((wake_reason & pm->wake_mask) == 0U) return HAKIOS_PM_ERR_NO_WAKE_SRC;
    pm->state = HAKIOS_PM_RESUMING;
    pm->last_wake_reason = wake_reason & pm->wake_mask;
    for (int i = HAKIOS_PM_DEV_COUNT - 1; i >= 0; i--) {
        if (pm->dev_suspended[i]) {
            ops->resume_fn((hakios_pm_dev_id_t)i, ops->ctx);
            pm->dev_suspended[i] = false;
        }
    }
    pm->state = HAKIOS_PM_AWAKE;
    return HAKIOS_PM_OK;
}

#if defined(KERNEL) || defined(MACH_KERNEL_PRIVATE)
#include <libkern/libkern.h>
#include <mach/vm_types.h>
#include <sys/sysctl.h>

extern vm_offset_t ml_io_map(vm_offset_t, vm_size_t);

struct pm_selftest_trace {
    int fail_dev;
    int q_order[HAKIOS_PM_DEV_COUNT];
    int q_cnt;
    int r_order[HAKIOS_PM_DEV_COUNT];
    int r_cnt;
};

static bool
pm_st_quiesce(hakios_pm_dev_id_t dev, void *ctx)
{
    struct pm_selftest_trace *t = (struct pm_selftest_trace *)ctx;
    if ((int)dev == t->fail_dev) {
        return false;
    }
    if (t->q_cnt < HAKIOS_PM_DEV_COUNT) {
        t->q_order[t->q_cnt++] = (int)dev;
    }
    return true;
}

static bool
pm_st_resume(hakios_pm_dev_id_t dev, void *ctx)
{
    struct pm_selftest_trace *t = (struct pm_selftest_trace *)ctx;
    if (t->r_cnt < HAKIOS_PM_DEV_COUNT) {
        t->r_order[t->r_cnt++] = (int)dev;
    }
    return true;
}

static int
pm_suspend_sysctl SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2;
    struct pm_selftest_trace tr;
    hakios_pm_ops_t ops = { pm_st_quiesce, pm_st_resume, &tr };
    hakios_pm_ctx_t pm;

    /* 1. Empty wake source guard */
    hakios_mt6895_pm_init(&pm, 0U);
    memset(&tr, 0, sizeof(tr));
    tr.fail_dev = -1;
    hakios_pm_rc_t rc_nowake = hakios_mt6895_pm_enter_suspend(&pm, &ops, true);

    /* 2. Active VCP & USB-CDC busy guards */
    hakios_mt6895_pm_init(&pm, HAKIOS_WAKE_PWRKEY | HAKIOS_WAKE_TOUCH | HAKIOS_WAKE_RTC);
    pm.vcp_active = true;
    hakios_pm_rc_t rc_vcp = hakios_mt6895_pm_enter_suspend(&pm, &ops, true);
    pm.vcp_active = false;
    pm.usb_cdc_active = true;
    hakios_pm_rc_t rc_usb = hakios_mt6895_pm_enter_suspend(&pm, &ops, true);
    pm.usb_cdc_active = false;

    /* 3. Mid-suspend fault on GPU (dev 3) -> LIFO rollback 2,1,0 */
    memset(&tr, 0, sizeof(tr));
    tr.fail_dev = HAKIOS_PM_DEV_GPU;
    hakios_pm_rc_t rc_fail = hakios_mt6895_pm_enter_suspend(&pm, &ops, true);
    bool rb_ok = (rc_fail == HAKIOS_PM_ERR_DEV_FAIL && pm.state == HAKIOS_PM_AWAKE &&
                  tr.q_cnt == 3 && tr.r_cnt == 3 &&
                  tr.r_order[0] == HAKIOS_PM_DEV_AUDIO &&
                  tr.r_order[1] == HAKIOS_PM_DEV_TOUCH &&
                  tr.r_order[2] == HAKIOS_PM_DEV_DISPLAY &&
                  !pm.dev_suspended[0] && !pm.dev_suspended[1] && !pm.dev_suspended[2]);

    /* 4. Clean 5-device suspend + unauthorized wake block + LIFO resume */
    memset(&tr, 0, sizeof(tr));
    tr.fail_dev = -1;
    hakios_pm_rc_t rc_sus = hakios_mt6895_pm_enter_suspend(&pm, &ops, true);
    hakios_pm_rc_t rc_badw = hakios_mt6895_pm_resume(&pm, &ops, HAKIOS_WAKE_MODEM_CCIF);
    hakios_pm_rc_t rc_res = hakios_mt6895_pm_resume(&pm, &ops, HAKIOS_WAKE_PWRKEY);
    bool lifo_ok = (rc_sus == HAKIOS_PM_OK && rc_badw == HAKIOS_PM_ERR_NO_WAKE_SRC &&
                    rc_res == HAKIOS_PM_OK && pm.state == HAKIOS_PM_AWAKE &&
                    pm.psci_power_state == PSCI_POWER_STATE_POWERDOWN &&
                    pm.last_wake_reason == HAKIOS_WAKE_PWRKEY &&
                    tr.q_cnt == 5 && tr.r_cnt == 5 &&
                    tr.r_order[0] == HAKIOS_PM_DEV_VCP && tr.r_order[4] == HAKIOS_PM_DEV_DISPLAY);

    /* Strictly read-only SPM status check (0x1c001f34/0xf38; ZERO writes, ZERO SMC). */
    static vm_offset_t spm_va;
    if (!spm_va) {
        spm_va = ml_io_map((vm_offset_t)MT6895_SPM_SLEEP_PA, MT6895_SPM_SLEEP_SIZE);
    }
    uint32_t f34 = 0, f38 = 0;
    if (spm_va) {
        f34 = *(const volatile uint32_t *)(spm_va + 0xf34U);
        f38 = *(const volatile uint32_t *)(spm_va + 0xf38U);
    }

    /* 5. Wave 58 s2idle staged suspend/resume & CHG_EN=0 / disp_hz_clamp=0 verifier */
    hk_pm_suspend_t w58;
    hakios_pm_suspend_init(&w58);
    bool w58_ok = w58.ro_locked && !w58.chg_en_allowed && (w58.disp_hz_clamp == 0u);
    w58_ok = w58_ok && !hakios_pm_suspend_set_wake_mask(&w58, HK_PM_WAKE_TOUCH);
    w58_ok = w58_ok && hakios_pm_suspend_set_wake_mask(&w58, HK_PM_WAKE_PWRKEY | HK_PM_WAKE_TOUCH | HK_PM_WAKE_USBC | HK_PM_WAKE_RTC);
    w58_ok = w58_ok && !hakios_pm_suspend_enter(&w58, false, true, 50000, 32000) && (w58.abort_cnt == 1u);
    w58_ok = w58_ok && hakios_pm_suspend_enter(&w58, true, true, 50000, 32000) &&
             (w58.stage == HK_PM_STAGE_S2IDLE) && w58.audio_pwdn && w58.bl_zero && w58.otg_5v_off && !w58.chg_en_allowed;
    w58_ok = w58_ok && !hakios_pm_suspend_resume(&w58, HK_PM_WAKE_MODEM);
    w58_ok = w58_ok && hakios_pm_suspend_resume(&w58, HK_PM_WAKE_PWRKEY) &&
             (w58.stage == HK_PM_STAGE_AWAKE) && (w58.resume_cnt == 1u) && !w58.chg_en_allowed && (w58.disp_hz_clamp == 0u);
    char w58_fmt[192] = {0};
    w58_ok = w58_ok && (hakios_pm_suspend_format(&w58, w58_fmt, sizeof(w58_fmt)) > 0);

    bool all_ok = (rc_nowake == HAKIOS_PM_ERR_NO_WAKE_SRC &&
                   rc_vcp == HAKIOS_PM_ERR_BUSY_VCP &&
                   rc_usb == HAKIOS_PM_ERR_BUSY_USB_CDC &&
                   rb_ok && lifo_ok && w58_ok);

    char buf[512];
    snprintf(buf, sizeof(buf),
        "pm_suspend: ok=%d w58_ok=%d (%s) guards=(nowake=%d,vcp=%d,usb=%d) rb_ok=%d lifo_ok=%d "
        "cnt=(sus=%u,abrt=%u) psci=0x%x spm_ro=(0x%x,0x%x) hz_clamp=0 ro=1",
        (int)all_ok, (int)w58_ok, w58_fmt, (int)rc_nowake, (int)rc_vcp, (int)rc_usb,
        (int)rb_ok, (int)lifo_ok, pm.suspend_count, pm.abort_count,
        pm.psci_power_state, f34, f38);
    return SYSCTL_OUT(req, buf, strlen(buf) + 1);
}

SYSCTL_DECL(_kern_hakios);
SYSCTL_PROC(_kern_hakios, OID_AUTO, pm_suspend, CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, pm_suspend_sysctl, "A", "MT6895 PSCI/SPM ordered suspend & LIFO rollback self-test");
#endif
