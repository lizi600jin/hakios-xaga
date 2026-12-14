#ifndef HAKIOS_MT6895_PM_SUSPEND_H
#define HAKIOS_MT6895_PM_SUSPEND_H

#include <stdint.h>
#include <stdbool.h>

/* Real xaga DTB verified PM/SPM/SSPM physical bases */
#define MT6895_SPM_SLEEP_PA         0x1c001000ULL
#define MT6895_SPM_SLEEP_SIZE       0x1000U
#define MT6895_SSPM_BASE_PA         0x1c340000ULL

/* ARM PSCI 1.0 SMC64 function IDs */
#define PSCI_1_0_FN64_CPU_SUSPEND   0xC4000001U
#define PSCI_1_0_FN_SYSTEM_SUSPEND  0xC400000EU
#define PSCI_POWER_STATE_STANDBY    0x00010000U
#define PSCI_POWER_STATE_POWERDOWN  0x01010001U

/* Allowed wake sources on xaga */
#define HAKIOS_WAKE_PWRKEY          (1U << 0)
#define HAKIOS_WAKE_TOUCH           (1U << 1)
#define HAKIOS_WAKE_USB_VBUS        (1U << 2)
#define HAKIOS_WAKE_RTC             (1U << 3)
#define HAKIOS_WAKE_MODEM_CCIF      (1U << 4)
#define HAKIOS_WAKE_ALLOWED_MASK    0x1FU

typedef enum {
    HAKIOS_PM_DEV_DISPLAY = 0,
    HAKIOS_PM_DEV_TOUCH   = 1,
    HAKIOS_PM_DEV_AUDIO   = 2,
    HAKIOS_PM_DEV_GPU     = 3,
    HAKIOS_PM_DEV_VCP     = 4,
    HAKIOS_PM_DEV_COUNT   = 5,
} hakios_pm_dev_id_t;

typedef enum {
    HAKIOS_PM_AWAKE      = 0,
    HAKIOS_PM_QUIESCING  = 1,
    HAKIOS_PM_SUSPENDED  = 2,
    HAKIOS_PM_RESUMING   = 3,
} hakios_pm_state_t;

typedef enum {
    HAKIOS_PM_OK               = 0,
    HAKIOS_PM_ERR_BUSY_VCP     = 1,
    HAKIOS_PM_ERR_BUSY_USB_CDC = 2,
    HAKIOS_PM_ERR_NO_WAKE_SRC  = 3,
    HAKIOS_PM_ERR_DEV_FAIL     = 4,
    HAKIOS_PM_ERR_BAD_STATE    = 5,
} hakios_pm_rc_t;

typedef struct {
    bool (*quiesce_fn)(hakios_pm_dev_id_t dev, void *ctx);
    bool (*resume_fn)(hakios_pm_dev_id_t dev, void *ctx);
    void *ctx;
} hakios_pm_ops_t;

typedef struct {
    hakios_pm_state_t state;
    uint32_t          wake_mask;
    uint32_t          last_wake_reason;
    bool              dev_suspended[HAKIOS_PM_DEV_COUNT];
    bool              vcp_active;
    bool              usb_cdc_active;
    uint32_t          suspend_count;
    uint32_t          abort_count;
    uint32_t          psci_power_state;
} hakios_pm_ctx_t;

void hakios_mt6895_pm_init(hakios_pm_ctx_t *pm, uint32_t wake_mask);
hakios_pm_rc_t hakios_mt6895_pm_enter_suspend(hakios_pm_ctx_t *pm, const hakios_pm_ops_t *ops, bool deep_powerdown);
hakios_pm_rc_t hakios_mt6895_pm_resume(hakios_pm_ctx_t *pm, const hakios_pm_ops_t *ops, uint32_t wake_reason);
#endif
