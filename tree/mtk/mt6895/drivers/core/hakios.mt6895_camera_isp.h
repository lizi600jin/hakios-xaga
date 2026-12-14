#ifndef HAKIOS_MT6895_CAMERA_ISP_H
#define HAKIOS_MT6895_CAMERA_ISP_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Real xaga DTB verified SENINF / MIPI-CSI2 RX physical bases */
#define MT6895_SENINF_TOP_PA     0x1a010000ULL
#define MT6895_SENINF_TOP_SIZE   0x20000U
#define MT6895_CSI_RX_PA         0x11c80000ULL
#define MT6895_CSI_RX_SIZE       0x20000U
#define MT6895_SENINF_NUM_PORTS  10U

typedef enum {
    HAKIOS_CAM_SLOT_MAIN  = 0, /* S5KHM2 (0x1ad2) / S5KGW1 (0x0971), 4-lane CSI0 */
    HAKIOS_CAM_SLOT_FRONT = 1, /* OV16A1Q (0x5616), 4-lane CSI1 */
    HAKIOS_CAM_SLOT_UW    = 2, /* S5K4H7 (0x487b), 4-lane CSI2 */
    HAKIOS_CAM_SLOT_MACRO = 3, /* GC02M1 (0x02e0) / OV02B10 (0x002b), 1-lane CSI3 */
    HAKIOS_CAM_SLOT_COUNT = 4,
} hakios_cam_slot_t;

typedef enum {
    HAKIOS_CAM_RAIL_AVDD      = 0,
    HAKIOS_CAM_RAIL_DVDD      = 1,
    HAKIOS_CAM_RAIL_DOVDD     = 2,
    HAKIOS_CAM_RAIL_MCLK      = 3,
    HAKIOS_CAM_RAIL_XSHUTDOWN = 4,
    HAKIOS_CAM_RAIL_COUNT     = 5,
} hakios_cam_rail_t;

typedef struct {
    hakios_cam_slot_t slot;
    const char       *dt_name;
    uint16_t          chip_id;
    uint8_t           i2c_addr_7b;
    uint8_t           csi_lanes;
    uint8_t           seninf_mux;
    uint32_t          preview_w;
    uint32_t          preview_h;
} hakios_cam_sensor_desc_t;

typedef struct {
    bool (*rail_set_fn)(hakios_cam_slot_t slot, hakios_cam_rail_t rail, bool on, void *ctx);
    bool (*i2c_read16_fn)(hakios_cam_slot_t slot, uint8_t addr7, uint16_t reg, uint16_t *val, void *ctx);
    void *ctx;
} hakios_cam_ops_t;

typedef struct {
    bool     powered;
    uint32_t active_rails_mask;
    uint16_t detected_chip_id;
    uint8_t  seninf_mux;
    uint8_t  csi_lanes;
    uint32_t raw10_stride_bytes;
} hakios_cam_state_t;

const hakios_cam_sensor_desc_t *hakios_mt6895_cam_get_desc(hakios_cam_slot_t slot, uint16_t chip_id);
uint32_t hakios_mt6895_cam_raw10_stride(uint32_t width_px);
bool hakios_mt6895_cam_probe_slot(hakios_cam_slot_t slot, const hakios_cam_ops_t *ops, hakios_cam_state_t *st);
void hakios_mt6895_cam_power_down(hakios_cam_slot_t slot, const hakios_cam_ops_t *ops, hakios_cam_state_t *st);
#endif
