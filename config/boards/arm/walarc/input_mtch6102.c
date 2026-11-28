/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: Apache-2.0
 *
 * Microchip MTCH6102 Low-Power Projected Capacitive Touchpad Driver for ZMK
 * Aligned with the SensWear reference driver (mtch6102.c / mtch6102_registers.h)
 * and configured for Walarc Module Slot 2 (MOD2 / J3):
 *   - 4 X-channels (RX0..RX3 -> COL_0..COL_3)
 *   - 9 Y-channels (RX4..RX12 -> ROW_0..ROW_8)
 *   - Full 35-register configuration block (0x20..0x42) + MODE/MODECON + CMD.CFG polling
 *   - Firmware ID verification (0x02, minor, 0x00, 0x12)
 */

#define DT_DRV_COMPAT microchip_mtch6102

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/spinlock.h>
#include <drivers/ext_power.h>
#include <string.h>

#include "walarc_tetris.h"
#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#include <zmk/keymap.h>
#endif

LOG_MODULE_REGISTER(mtch6102, LOG_LEVEL_INF);

/* Core RAM Registers (0x00..0x06) */
enum mtch6102_core_register_type {
    mtch6102_core_FWMajor = 0x00,
    mtch6102_core_FWMinor = 0x01,
    mtch6102_core_APPIDH  = 0x02,
    mtch6102_core_APPIDL  = 0x03,
    mtch6102_core_CMD     = 0x04,
    mtch6102_core_MODE    = 0x05,
    mtch6102_core_MODECON = 0x06,
};

/* Touch RAM Registers (0x10..0x15) */
enum mtch6102_touch_register_type {
    mtch6102_touch_TOUCHSTATE   = 0x10,
    mtch6102_touch_TOUCHX       = 0x11,
    mtch6102_touch_TOUCHY       = 0x12,
    mtch6102_touch_TOUCHLSB     = 0x13,
    mtch6102_touch_GESTURESTATE = 0x14,
    mtch6102_touch_GESTUREDIAG  = 0x15,
};

/* Configuration RAM Registers (0x20..0x43) */
enum mtch6102_configuration_register_type {
    mtch6102_config_NumberOfXChannels = 0x20,
    mtch6102_config_NumberOfYChannels,
    mtch6102_config_ScanCount,
    mtch6102_config_TouchThreshX,
    mtch6102_config_TouchThreshY,
    mtch6102_config_ActivePeriodL,
    mtch6102_config_ActivePeriodH,
    mtch6102_config_IdlePeriodL,
    mtch6102_config_IdlePeriodH,
    mtch6102_config_IdleTimeout,
    mtch6102_config_Hysteresis,
    mtch6102_config_DebounceUp,
    mtch6102_config_DebounceDown,
    mtch6102_config_BaseIntervalL,
    mtch6102_config_BaseIntervalH,
    mtch6102_config_BasePosFilter,
    mtch6102_config_BaseNegFilter,
    mtch6102_config_FilterType,
    mtch6102_config_FilterStrength,
    mtch6102_config_BaseFilterType,
    mtch6102_config_BaseFilterStrength,
    mtch6102_config_LargeActivationThreshL,
    mtch6102_config_LargeActivationThreshH,
    mtch6102_config_HorizontalSwipeDistance,
    mtch6102_config_VerticalSwipeDistance,
    mtch6102_config_SwipeHoldBoundary,
    mtch6102_config_TapDistance,
    mtch6102_config_DistanceBetweenTaps,
    mtch6102_config_TapHoldTimeL,
    mtch6102_config_TapHoldTimeH,
    mtch6102_config_GestureClickTime,
    mtch6102_config_SwipeHoldThresh,
    mtch6102_config_MinSwipeVelocity,
    mtch6102_config_HorizontalGestureAngle,
    mtch6102_config_VerticalGestureAngle,
    mtch6102_config_I2CAddr,
};

#define MTCH6102_CONFIGURATION_REGISTER_COUNT \
    ((uint8_t)(mtch6102_config_I2CAddr - mtch6102_config_NumberOfXChannels + 1U))

#define MTCH6102_CONFIGURATION_INDEX(register_id) \
    ((uint8_t)((register_id) - mtch6102_config_NumberOfXChannels))

/* Gesture codes (0x14) */
enum mtch6102_gesture_type {
    mtch6102_gesture_None              = 0x00,
    mtch6102_gesture_SingleClick       = 0x10,
    mtch6102_gesture_ClickAndHold      = 0x11,
    mtch6102_gesture_DoubleClick       = 0x20,
    mtch6102_gesture_DownSwipe         = 0x31,
    mtch6102_gesture_DownSwipeAndHold  = 0x32,
    mtch6102_gesture_RightSwipe        = 0x41,
    mtch6102_gesture_RightSwipeAndHold = 0x42,
    mtch6102_gesture_UpSwipe           = 0x51,
    mtch6102_gesture_UpSwipeAndHold    = 0x52,
    mtch6102_gesture_LeftSwipe         = 0x61,
    mtch6102_gesture_LeftSwipeAndHold  = 0x62,
};

/* Custom gesture events forwarded over zmk,input-split via INPUT_EV_MSC */
enum walarc_trackpad_gesture_event {
    WALARC_TP_EV_TOUCH_START = 1,
    WALARC_TP_EV_TAP         = 2,
    WALARC_TP_EV_SWIPE_RIGHT = 3,
    WALARC_TP_EV_SWIPE_LEFT  = 4,
};

/* CMD Register Bits (0x04) */
#define MTCH6102_CMD_NV               BIT(7)
#define MTCH6102_CMD_DEF              BIT(6)
#define MTCH6102_CMD_CFG              BIT(5)
#define MTCH6102_CMD_MFG              BIT(3)
#define MTCH6102_CMD_BS               BIT(0)

/* MODE Register Values (0x05) */
#define MTCH6102_MODE_STANDBY         0x00
#define MTCH6102_MODE_GESTURE_ONLY    0x01
#define MTCH6102_MODE_TOUCH_ONLY      0x02
#define MTCH6102_MODE_FULL            0x03

/* TOUCHSTATE Bits (0x10) */
#define MTCH6102_TOUCHSTATE_TCH       BIT(0)
#define MTCH6102_TOUCHSTATE_GES       BIT(1)
#define MTCH6102_TOUCHSTATE_LRG       BIT(2)

#define MTCH6102_CLICK_RELEASE_MS     30
#define MTCH6102_ACTIVE_POLL_MS       12
#define MTCH6102_RECOVERY_MS          100
#define MTCH6102_PROBE_INTERVAL_MS    2000

/* Half-period delay in microseconds (~50 kHz I2C clock for 13 kOhm internal pull-up) */
#define I2C_HALF_PERIOD_US            10
#define I2C_STRETCH_TIMEOUT_US        5000

struct mtch6102_position {
    bool touched;
    uint16_t x;
    uint16_t y;
    uint8_t touch_state;
};

struct mtch6102_config {
    uint8_t i2c_addr;
    struct gpio_dt_spec sda_gpio;
    struct gpio_dt_spec scl_gpio;
    struct gpio_dt_spec alt_scl_gpio;
    struct gpio_dt_spec int_gpio;
    uint8_t rx_channels;
    uint8_t tx_channels;
    int16_t sensitivity;
    bool tap_to_click;
    bool scroll_only;
    bool swap_xy;
    bool invert_x;
    bool invert_y;
};

struct mtch6102_data {
    const struct device *dev;
    const struct gpio_dt_spec *active_scl;
    struct gpio_callback int_gpio_cb;
    struct k_work_delayable work;
    struct k_work_delayable click_release_work;
    struct k_work_delayable probe_work;
    uint16_t prev_x;
    uint16_t prev_y;
    uint16_t touch_start_x;
    uint16_t touch_start_y;
    uint16_t touch_max_travel;
    uint16_t touch_max_dx;
    uint16_t touch_max_dy;
    int16_t last_net_dx;
    int16_t last_net_dy;
    int16_t rem_x;
    int16_t rem_y;
    uint32_t probe_count;
    int64_t last_pos_log_ms;
    int64_t touch_start_ms;
    int64_t last_tap_release_ms;
    int64_t last_gesture_emit_ms;
    int64_t button_down_ms;
    uint8_t last_frame;
    bool has_frame;
    bool prev_touch;
    bool tap_armed;
    bool holding_button;
    bool swipe_fired;
    bool vertical_slide;
    bool present;
    bool cb_added;
    bool irq_configured;
    bool suspended;
    bool fold_sleeping;
};

/* --- Open-Drain Clock-Stretch-Safe I2C Transport --- */

static inline void bb_sda_high(const struct gpio_dt_spec *sda)
{
    gpio_pin_set_raw(sda->port, sda->pin, 1);
}

static inline void bb_sda_low(const struct gpio_dt_spec *sda)
{
    gpio_pin_set_raw(sda->port, sda->pin, 0);
}

static inline int bb_sda_read(const struct gpio_dt_spec *sda)
{
    return (gpio_pin_get_raw(sda->port, sda->pin) > 0) ? 1 : 0;
}

static inline void bb_scl_low(const struct gpio_dt_spec *scl)
{
    gpio_pin_set_raw(scl->port, scl->pin, 0);
}

static inline int bb_scl_read(const struct gpio_dt_spec *scl)
{
    return (gpio_pin_get_raw(scl->port, scl->pin) > 0) ? 1 : 0;
}

static bool bb_scl_high_wait(const struct gpio_dt_spec *scl)
{
    gpio_pin_set_raw(scl->port, scl->pin, 1);
    k_busy_wait(2);
    for (int t = 0; t < I2C_STRETCH_TIMEOUT_US; t++) {
        if (bb_scl_read(scl) == 1) {
            /* Allow RC rise time from nRF V_IH (~1.4V) past MTCH6102 V_IH (0.7*VDD = 2.1V) */
            k_busy_wait(4);
            return true;
        }
        k_busy_wait(1);
    }
    return false;
}

static void bb_bus_recover(const struct gpio_dt_spec *sda, const struct gpio_dt_spec *scl)
{
    bb_sda_high(sda);
    bb_scl_high_wait(scl);
    k_busy_wait(I2C_HALF_PERIOD_US);

    for (int i = 0; i < 9; i++) {
        if (bb_sda_read(sda) == 1) {
            break;
        }
        bb_scl_low(scl);
        k_busy_wait(I2C_HALF_PERIOD_US);
        bb_scl_high_wait(scl);
        k_busy_wait(I2C_HALF_PERIOD_US);
    }

    bb_sda_low(sda);
    k_busy_wait(I2C_HALF_PERIOD_US);
    bb_scl_high_wait(scl);
    k_busy_wait(I2C_HALF_PERIOD_US);
    bb_sda_high(sda);
    k_busy_wait(I2C_HALF_PERIOD_US);
}

static void bb_start(const struct gpio_dt_spec *sda, const struct gpio_dt_spec *scl)
{
    bb_sda_high(sda);
    bb_scl_high_wait(scl);
    k_busy_wait(I2C_HALF_PERIOD_US);
    bb_sda_low(sda);
    k_busy_wait(I2C_HALF_PERIOD_US);
    bb_scl_low(scl);
    k_busy_wait(I2C_HALF_PERIOD_US);
}

static void bb_stop(const struct gpio_dt_spec *sda, const struct gpio_dt_spec *scl)
{
    bb_sda_low(sda);
    k_busy_wait(I2C_HALF_PERIOD_US);
    bb_scl_high_wait(scl);
    k_busy_wait(I2C_HALF_PERIOD_US);
    bb_sda_high(sda);
    k_busy_wait(I2C_HALF_PERIOD_US);
}

static bool bb_write_byte(const struct gpio_dt_spec *sda, const struct gpio_dt_spec *scl,
                          uint8_t byte)
{
    for (int bit = 7; bit >= 0; bit--) {
        if ((byte >> bit) & 1) {
            bb_sda_high(sda);
        } else {
            bb_sda_low(sda);
        }
        k_busy_wait(I2C_HALF_PERIOD_US);
        if (!bb_scl_high_wait(scl)) {
            return false;
        }
        k_busy_wait(I2C_HALF_PERIOD_US);
        bb_scl_low(scl);
        k_busy_wait(I2C_HALF_PERIOD_US / 2);
    }

    bb_sda_high(sda);
    k_busy_wait(I2C_HALF_PERIOD_US);
    if (!bb_scl_high_wait(scl)) {
        return false;
    }
    k_busy_wait(I2C_HALF_PERIOD_US / 2);
    int ack = (bb_sda_read(sda) == 0);
    k_busy_wait(I2C_HALF_PERIOD_US / 2);
    bb_scl_low(scl);
    k_busy_wait(I2C_HALF_PERIOD_US * 3);

    return ack;
}

static uint8_t bb_read_byte(const struct gpio_dt_spec *sda, const struct gpio_dt_spec *scl,
                            bool send_ack)
{
    uint8_t val = 0;
    bb_sda_high(sda);

    for (int bit = 7; bit >= 0; bit--) {
        k_busy_wait(I2C_HALF_PERIOD_US);
        bb_scl_high_wait(scl);
        k_busy_wait(I2C_HALF_PERIOD_US / 2);
        if (bb_sda_read(sda)) {
            val |= BIT(bit);
        }
        k_busy_wait(I2C_HALF_PERIOD_US / 2);
        bb_scl_low(scl);
        k_busy_wait(I2C_HALF_PERIOD_US / 2);
    }

    if (send_ack) {
        bb_sda_low(sda);
    } else {
        bb_sda_high(sda);
    }
    k_busy_wait(I2C_HALF_PERIOD_US);
    bb_scl_high_wait(scl);
    k_busy_wait(I2C_HALF_PERIOD_US);
    bb_scl_low(scl);
    /* Hold SDA at ACK level after 9th SCL falling edge so PIC MSSP latches ACK=0 */
    k_busy_wait(I2C_HALF_PERIOD_US);
    bb_sda_high(sda);
    /* Allow PIC MSSP ISR to load next register byte into SSPBUF before next clock */
    k_busy_wait(I2C_HALF_PERIOD_US * 3);

    return val;
}

static int mtch6102_burst_read(const struct device *dev, uint8_t reg, uint8_t *buf, size_t len)
{
    const struct mtch6102_config *cfg = dev->config;
    struct mtch6102_data *data = dev->data;
    const struct gpio_dt_spec *sda = &cfg->sda_gpio;
    const struct gpio_dt_spec *scl = data->active_scl;

    bb_start(sda, scl);
    if (!bb_write_byte(sda, scl, (cfg->i2c_addr << 1) | 0)) {
        bb_stop(sda, scl);
        return -EIO;
    }
    if (!bb_write_byte(sda, scl, reg)) {
        bb_stop(sda, scl);
        return -EIO;
    }

    bb_start(sda, scl);
    if (!bb_write_byte(sda, scl, (cfg->i2c_addr << 1) | 1)) {
        bb_stop(sda, scl);
        return -EIO;
    }
    for (size_t i = 0; i < len; i++) {
        buf[i] = bb_read_byte(sda, scl, (i + 1) < len);
    }
    bb_stop(sda, scl);
    return 0;
}

static int mtch6102_write_register(const struct device *dev, uint8_t reg, uint8_t val)
{
    const struct mtch6102_config *cfg = dev->config;
    struct mtch6102_data *data = dev->data;
    const struct gpio_dt_spec *sda = &cfg->sda_gpio;
    const struct gpio_dt_spec *scl = data->active_scl;

    bb_start(sda, scl);
    if (!bb_write_byte(sda, scl, (cfg->i2c_addr << 1) | 0)) {
        bb_stop(sda, scl);
        return -EIO;
    }
    if (!bb_write_byte(sda, scl, reg)) {
        bb_stop(sda, scl);
        return -EIO;
    }
    if (!bb_write_byte(sda, scl, val)) {
        bb_stop(sda, scl);
        return -EIO;
    }
    bb_stop(sda, scl);
    return 0;
}

/**
 * Decode a 4-byte touch register burst starting at TOUCHSTATE (0x10..0x13),
 * matching the SensWear reference implementation in mtch6102.c.
 */
static void mtch6102_decode_position(struct mtch6102_position *pos, const uint8_t rx[4])
{
    pos->touch_state = rx[0];
    pos->touched = (rx[0] & MTCH6102_TOUCHSTATE_TCH) != 0U;

    if (!pos->touched) {
        pos->x = 0U;
        pos->y = 0U;
        return;
    }

    pos->x = ((uint16_t)rx[1] << 4) | (uint16_t)((rx[3] >> 4) & 0x0FU);
    pos->y = ((uint16_t)rx[2] << 4) | (uint16_t)(rx[3] & 0x0FU);
}

static void mtch6102_click_release_cb(struct k_work *work)
{
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct mtch6102_data *data = CONTAINER_OF(dwork, struct mtch6102_data, click_release_work);

    input_report_key(data->dev, INPUT_BTN_0, 0, true, K_NO_WAIT);
}

static struct k_spinlock g_trackpad_lock;
static const struct device *g_trackpad_dev;
static bool g_trackpad_present;
static bool g_trackpad_suspended;
static bool g_trackpad_touched;
static uint16_t g_trackpad_x;
static uint16_t g_trackpad_y;
static uint16_t g_trackpad_max_x = 208U;
static uint16_t g_trackpad_max_y = 528U;
static int64_t g_trackpad_last_touch_ms = -100000LL;

void walarc_trackpad_set_folded_sleep(bool sleep)
{
    const struct device *dev = g_trackpad_dev;
    if (dev == NULL) {
        return;
    }
    struct mtch6102_data *data = dev->data;
    data->fold_sleeping = sleep;
    if (sleep) {
        k_work_cancel_delayable(&data->probe_work);
        k_work_reschedule(&data->work, K_NO_WAIT);
    } else if (!data->suspended) {
        data->probe_count = 0;
        k_work_reschedule(&data->probe_work, K_MSEC(20));
    }
}

void walarc_trackpad_get_touch_state(bool *touched, uint16_t *x, uint16_t *y,
                                     uint16_t *max_x, uint16_t *max_y)
{
    K_SPINLOCK(&g_trackpad_lock) {
        *touched = g_trackpad_touched;
        *x = g_trackpad_x;
        *y = g_trackpad_y;
        *max_x = g_trackpad_max_x;
        *max_y = g_trackpad_max_y;
    }
}

void walarc_trackpad_get_power_info(bool *present, bool *suspended, bool *touched,
                                    int64_t *last_touch_ms)
{
    K_SPINLOCK(&g_trackpad_lock) {
        *present = g_trackpad_present;
        *suspended = g_trackpad_suspended;
        *touched = g_trackpad_touched;
        *last_touch_ms = g_trackpad_last_touch_ms;
    }
}

static void mtch6102_work_cb(struct k_work *work)
{
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct mtch6102_data *data = CONTAINER_OF(dwork, struct mtch6102_data, work);
    const struct device *dev = data->dev;
    const struct mtch6102_config *cfg = dev->config;

    if (data->fold_sleeping) {
        if (data->irq_configured) {
            gpio_pin_interrupt_configure_dt(&cfg->int_gpio, GPIO_INT_DISABLE);
            data->irq_configured = false;
        }
        k_work_cancel_delayable(&data->probe_work);
        k_work_cancel_delayable(&data->click_release_work);
        if (data->holding_button) {
            data->holding_button = false;
            input_report_key(dev, INPUT_BTN_0, 0, true, K_NO_WAIT);
        }
        K_SPINLOCK(&g_trackpad_lock) {
            g_trackpad_touched = false;
        }
        if (data->present && !data->suspended) {
            (void)mtch6102_write_register(dev, mtch6102_core_MODE, MTCH6102_MODE_STANDBY);
            data->present = false;
        }
        data->prev_touch = false;
        data->has_frame = false;
        return;
    }

    if (!data->present || data->suspended) {
        return;
    }

    /* Read 6-byte burst from TOUCHSTATE (0x10..0x15), matching reference driver */
    uint8_t rx[6] = {0};
    int rc = mtch6102_burst_read(dev, mtch6102_touch_TOUCHSTATE, rx, sizeof(rx));
    if (rc < 0) {
        LOG_WRN("MTCH6102 I2C touch read failed (%d)", rc);
        k_work_reschedule(&data->work, K_MSEC(MTCH6102_RECOVERY_MS));
        return;
    }

    struct mtch6102_position pos;
    mtch6102_decode_position(&pos, rx);
    uint8_t gesture_state = rx[4];
    bool gesture_present = (pos.touch_state & MTCH6102_TOUCHSTATE_GES) != 0U;
    uint8_t frame = (pos.touch_state >> 4) & 0x0FU;

    int64_t now_ms = k_uptime_get();
    bool was_prev_touch = data->prev_touch;

    if (pos.touched) {
        if (data->prev_touch) {
            int16_t net_dx = (int16_t)pos.x - (int16_t)data->touch_start_x;
            int16_t net_dy = (int16_t)pos.y - (int16_t)data->touch_start_y;
            if (cfg->swap_xy) {
                int16_t tmp = net_dx;
                net_dx = net_dy;
                net_dy = tmp;
            }
            if (cfg->invert_x) {
                net_dx = -net_dx;
            }
            if (cfg->invert_y) {
                net_dy = -net_dy;
            }

            uint16_t dist_x = (net_dx < 0) ? (uint16_t)(-net_dx) : (uint16_t)net_dx;
            uint16_t dist_y = (net_dy < 0) ? (uint16_t)(-net_dy) : (uint16_t)net_dy;
            data->last_net_dx = net_dx;
            data->last_net_dy = net_dy;
            if (dist_x > data->touch_max_dx) {
                data->touch_max_dx = dist_x;
            }
            if (dist_y > data->touch_max_dy) {
                data->touch_max_dy = dist_y;
            }
            uint16_t travel = (dist_x > dist_y) ? dist_x : dist_y;
            if (travel > data->touch_max_travel) {
                data->touch_max_travel = travel;
            }

            if (!cfg->scroll_only && !data->swipe_fired && !data->vertical_slide) {
                if (data->touch_max_dy >= 64U && dist_y > dist_x) {
                    data->vertical_slide = true;
                } else if ((now_ms - data->touch_start_ms) <= 600 &&
                           dist_x >= 64U && dist_x > dist_y &&
                           data->touch_max_dy < 64U) {
                    data->swipe_fired = true;
                    data->last_gesture_emit_ms = now_ms;
                    input_report(dev, INPUT_EV_MSC, INPUT_MSC_SCAN,
                                 (net_dx > 0) ? WALARC_TP_EV_SWIPE_RIGHT
                                              : WALARC_TP_EV_SWIPE_LEFT,
                                 true, K_NO_WAIT);
                }
            }

            if (now_ms - data->last_pos_log_ms >= 100) {
                LOG_INF("MTCH6102 pos: x=%u y=%u%s",
                        pos.x, pos.y, data->holding_button ? " (btn_down)" : "");
                data->last_pos_log_ms = now_ms;
            }

            /* Only compute delta when a new acquisition frame arrives or coordinates change */
            if (!data->has_frame || frame != data->last_frame ||
                pos.x != data->prev_x || pos.y != data->prev_y) {
                int16_t dx = (int16_t)pos.x - (int16_t)data->prev_x;
                int16_t dy = (int16_t)pos.y - (int16_t)data->prev_y;

                if (cfg->swap_xy) {
                    int16_t tmp = dx;
                    dx = dy;
                    dy = tmp;
                }
                if (cfg->invert_x) {
                    dx = -dx;
                }
                if (cfg->invert_y) {
                    dy = -dy;
                }

                int16_t div = (cfg->sensitivity > 0) ? cfg->sensitivity : 1;
                int16_t total_x = dx + data->rem_x;
                int16_t total_y = dy + data->rem_y;

                int16_t rel_x = total_x / div;
                int16_t rel_y = total_y / div;

                data->rem_x = total_x - (rel_x * div);
                data->rem_y = total_y - (rel_y * div);

                if (cfg->scroll_only) {
                    bool suppress = false;
#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
                    suppress = zmk_keymap_layer_active(WALARC_TETRIS_LAYER);
#endif
                    if (rel_y != 0 && !suppress) {
                        input_report_rel(dev, INPUT_REL_WHEEL, -rel_y, true, K_NO_WAIT);
                    }
                } else if (rel_x != 0 || rel_y != 0) {
                    input_report_rel(dev, INPUT_REL_X, rel_x, false, K_NO_WAIT);
                    input_report_rel(dev, INPUT_REL_Y, rel_y, true, K_NO_WAIT);
                }
            }
        } else {
            LOG_INF("MTCH6102 touch detected: x=%u y=%u state=0x%02x",
                    pos.x, pos.y, pos.touch_state);
            data->touch_start_x = pos.x;
            data->touch_start_y = pos.y;
            data->touch_max_travel = 0;
            data->touch_max_dx = 0;
            data->touch_max_dy = 0;
            data->last_net_dx = 0;
            data->last_net_dy = 0;
            data->swipe_fired = false;
            data->vertical_slide = false;
            data->touch_start_ms = now_ms;
            data->last_pos_log_ms = now_ms;
            data->rem_x = 0;
            data->rem_y = 0;

            if (!cfg->scroll_only) {
                input_report(dev, INPUT_EV_MSC, INPUT_MSC_SCAN, WALARC_TP_EV_TOUCH_START,
                             true, K_NO_WAIT);
            }

            /* Second touch within 350 ms of a completed first tap -> press & hold left mouse button */
            if (cfg->tap_to_click && !cfg->scroll_only && data->tap_armed &&
                (now_ms - data->last_tap_release_ms) <= 350) {
                data->tap_armed = false;
                if (!data->holding_button) {
                    k_work_cancel_delayable(&data->click_release_work);
                    data->holding_button = true;
                    data->button_down_ms = now_ms;
                    LOG_INF("MTCH6102 double tap -> mouse down");
                    input_report_key(dev, INPUT_BTN_0, 1, true, K_NO_WAIT);
                }
            } else {
                data->tap_armed = false;
            }
        }

        data->prev_x = pos.x;
        data->prev_y = pos.y;
        data->prev_touch = true;
        data->last_frame = frame;
        data->has_frame = true;

        /*
         * Per MTCH6102 datasheet (DS40001750A §6.3), coordinate range is
         * 0..(64 * N), with 64 units between adjacent channels and 32 units
         * past the centerline of each outer edge (so for 4 X channels,
         * COL_0..COL_3 centers sit at 32, 96, 160, 224 within 0..256, and
         * midpoint is 128). Inset symmetrically by 24 units so reaching
         * either outer column hits 0% / 100% without hanging off the PCB.
         */
        uint16_t raw_max_x = (cfg->rx_channels > 0U) ? ((uint16_t)cfg->rx_channels * 64U) : 256U;
        uint16_t raw_max_y = (cfg->tx_channels > 0U) ? ((uint16_t)cfg->tx_channels * 64U) : 576U;
        uint16_t margin_x = (raw_max_x > 64U) ? 24U : 0U;
        uint16_t margin_y = (raw_max_y > 64U) ? 24U : 0U;
        uint16_t max_x = raw_max_x - (2U * margin_x);
        uint16_t max_y = raw_max_y - (2U * margin_y);
        uint16_t ui_x = (pos.x <= margin_x) ? 0U
                      : ((pos.x >= (raw_max_x - margin_x)) ? max_x : (pos.x - margin_x));
        uint16_t ui_y = (pos.y <= margin_y) ? 0U
                      : ((pos.y >= (raw_max_y - margin_y)) ? max_y : (pos.y - margin_y));

        if (cfg->swap_xy) {
            uint16_t tmp = ui_x;
            ui_x = ui_y;
            ui_y = tmp;
            tmp = max_x;
            max_x = max_y;
            max_y = tmp;
        }
        if (cfg->invert_x) {
            ui_x = max_x - ui_x;
        }
        if (cfg->invert_y) {
            ui_y = max_y - ui_y;
        }

        K_SPINLOCK(&g_trackpad_lock) {
            g_trackpad_max_x = max_x;
            g_trackpad_max_y = max_y;
            g_trackpad_x = ui_x;
            g_trackpad_y = ui_y;
            g_trackpad_touched = true;
            g_trackpad_last_touch_ms = now_ms;
        }
    } else {
        K_SPINLOCK(&g_trackpad_lock) {
            g_trackpad_touched = false;
        }
        if (data->prev_touch) {
            LOG_INF("MTCH6102 touch released (state=0x%02x)", pos.touch_state);
            bool was_holding = data->holding_button;
            if (data->holding_button) {
                data->holding_button = false;
                int64_t held_ms = now_ms - data->button_down_ms;
                LOG_INF("MTCH6102 release -> mouse up (held %lld ms)", held_ms);
                if (held_ms < MTCH6102_CLICK_RELEASE_MS) {
                    k_work_reschedule(&data->click_release_work,
                                      K_MSEC(MTCH6102_CLICK_RELEASE_MS - held_ms));
                } else {
                    input_report_key(dev, INPUT_BTN_0, 0, true, K_NO_WAIT);
                }
            }

            if (!cfg->scroll_only && !data->swipe_fired && !data->vertical_slide) {
                int64_t touch_dur_ms = now_ms - data->touch_start_ms;
                uint16_t end_dx = (data->last_net_dx < 0) ? (uint16_t)(-data->last_net_dx)
                                                          : (uint16_t)data->last_net_dx;
                uint16_t end_dy = (data->last_net_dy < 0) ? (uint16_t)(-data->last_net_dy)
                                                          : (uint16_t)data->last_net_dy;

                if (touch_dur_ms <= 500 && end_dx >= 48U &&
                    end_dx > (uint16_t)((end_dy * 5U) / 4U) &&
                    data->touch_max_dy < 64U) {
                    data->swipe_fired = true;
                    data->last_gesture_emit_ms = now_ms;
                    input_report(dev, INPUT_EV_MSC, INPUT_MSC_SCAN,
                                 (data->last_net_dx > 0) ? WALARC_TP_EV_SWIPE_RIGHT
                                                         : WALARC_TP_EV_SWIPE_LEFT,
                                 true, K_NO_WAIT);
                } else if (cfg->tap_to_click && touch_dur_ms <= 280 &&
                           data->touch_max_travel <= 45U) {
                    if (!was_holding) {
                        data->tap_armed = true;
                        data->last_tap_release_ms = now_ms;
                    }
                    data->last_gesture_emit_ms = now_ms;
                    input_report(dev, INPUT_EV_MSC, INPUT_MSC_SCAN, WALARC_TP_EV_TAP,
                                 true, K_NO_WAIT);
                }
            }
        }
        data->prev_touch = false;
        data->has_frame = false;
        data->rem_x = 0;
        data->rem_y = 0;
    }

    if (!cfg->scroll_only && gesture_present && !pos.touched && !was_prev_touch &&
        (now_ms - data->last_gesture_emit_ms) > 200) {
        if (cfg->tap_to_click && gesture_state == mtch6102_gesture_SingleClick &&
            !data->holding_button) {
            data->tap_armed = true;
            data->last_tap_release_ms = now_ms;
            data->last_gesture_emit_ms = now_ms;
            input_report(dev, INPUT_EV_MSC, INPUT_MSC_SCAN, WALARC_TP_EV_TAP,
                         true, K_NO_WAIT);
        } else if (gesture_state == mtch6102_gesture_RightSwipe) {
            data->last_gesture_emit_ms = now_ms;
            input_report(dev, INPUT_EV_MSC, INPUT_MSC_SCAN,
                         cfg->invert_x ? WALARC_TP_EV_SWIPE_LEFT : WALARC_TP_EV_SWIPE_RIGHT,
                         true, K_NO_WAIT);
        } else if (gesture_state == mtch6102_gesture_LeftSwipe) {
            data->last_gesture_emit_ms = now_ms;
            input_report(dev, INPUT_EV_MSC, INPUT_MSC_SCAN,
                         cfg->invert_x ? WALARC_TP_EV_SWIPE_RIGHT : WALARC_TP_EV_SWIPE_LEFT,
                         true, K_NO_WAIT);
        }
    }

    /*
     * Fast poll (12 ms) while touched or INT is asserted.
     * Once untouched and INT has released high, stop host I2C polling completely
     * when the falling-edge IRQ is armed so both nRF5340 and MTCH6102 sleep
     * undisturbed (<1 uA between IDLEPERIOD scans, DS40001750A §9.0 / Table 18-1)
     * and wake immediately via INT on the next touch.
     */
    bool int_active = (gpio_pin_get_raw(cfg->int_gpio.port, cfg->int_gpio.pin) == 0);
    if (pos.touched || int_active) {
        k_work_reschedule(&data->work, K_MSEC(MTCH6102_ACTIVE_POLL_MS));
    } else if (!data->irq_configured) {
        k_work_reschedule(&data->work, K_MSEC(MTCH6102_RECOVERY_MS));
    }
}

static void mtch6102_gpio_isr(const struct device *port, struct gpio_callback *cb,
                              gpio_port_pins_t pins)
{
    ARG_UNUSED(port);
    ARG_UNUSED(pins);
    struct mtch6102_data *data = CONTAINER_OF(cb, struct mtch6102_data, int_gpio_cb);

    k_work_reschedule(&data->work, K_NO_WAIT);
}

/**
 * Populate default configuration register block (0x20..0x43) and apply it
 * using the exact sequence from the reference mtch6102_apply_config():
 *   1. Write 0x20..0x42 (skipping 0x43 I2CAddr)
 *   2. Write MODE (0x05) = 0x03 and MODECON (0x06) = 0x00
 *   3. Write CMD (0x04) = BIT(5) (CFG) last to latch and baseline
 *   4. Poll CMD (0x04) every 5 ms up to 250 ms until BIT(5) clears
 *   5. Write MODE (0x05) = 0x03 to start active acquisition
 */
static int mtch6102_configure_chip(const struct device *dev)
{
    const struct mtch6102_config *cfg = dev->config;
    uint8_t configuration[MTCH6102_CONFIGURATION_REGISTER_COUNT] = {0};
    int ret;

    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_NumberOfXChannels)] = cfg->rx_channels;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_NumberOfYChannels)] = cfg->tx_channels;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_ScanCount)] = 0x06U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_TouchThreshX)] = 0x28U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_TouchThreshY)] = 0x20U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_ActivePeriodL)] = 0x85U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_ActivePeriodH)] = 0x02U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_IdlePeriodL)] = 0x4CU;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_IdlePeriodH)] = 0x06U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_IdleTimeout)] = 0x10U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_Hysteresis)] = 0x04U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_DebounceUp)] = 0x01U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_DebounceDown)] = 0x01U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_BaseIntervalL)] = 0x0AU;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_BaseIntervalH)] = 0x00U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_BasePosFilter)] = 0x14U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_BaseNegFilter)] = 0x14U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_FilterType)] = 0x02U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_FilterStrength)] = 0x01U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_BaseFilterType)] = 0x01U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_BaseFilterStrength)] = 0x05U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_LargeActivationThreshL)] = 0x00U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_LargeActivationThreshH)] = 0x00U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_HorizontalSwipeDistance)] = 0x40U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_VerticalSwipeDistance)] = 0x40U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_SwipeHoldBoundary)] = 0x19U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_TapDistance)] = 0x19U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_DistanceBetweenTaps)] = 0x40U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_TapHoldTimeL)] = 0x32U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_TapHoldTimeH)] = 0x00U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_GestureClickTime)] = 0x0CU;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_SwipeHoldThresh)] = 0x20U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_MinSwipeVelocity)] = 0x04U;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_HorizontalGestureAngle)] = 0x2DU;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_VerticalGestureAngle)] = 0x2DU;
    configuration[MTCH6102_CONFIGURATION_INDEX(mtch6102_config_I2CAddr)] = cfg->i2c_addr;

    for (uint8_t idx = 0U; idx < MTCH6102_CONFIGURATION_REGISTER_COUNT; ++idx) {
        uint8_t reg = (uint8_t)(mtch6102_config_NumberOfXChannels + idx);
        if (reg == (uint8_t)mtch6102_config_I2CAddr) {
            continue;
        }
        ret = mtch6102_write_register(dev, reg, configuration[idx]);
        if (ret != 0) {
            LOG_ERR("MTCH6102 configuration register 0x%02x write failed (%d)", reg, ret);
            return ret;
        }
    }

    uint8_t mode = cfg->tap_to_click ? MTCH6102_MODE_FULL : MTCH6102_MODE_TOUCH_ONLY;
    ret = mtch6102_write_register(dev, mtch6102_core_MODE, mode);
    if (ret != 0) {
        LOG_ERR("MTCH6102 MODE write failed (%d)", ret);
        return ret;
    }

    ret = mtch6102_write_register(dev, mtch6102_core_MODECON, 0x00U);
    if (ret != 0) {
        LOG_ERR("MTCH6102 MODECON write failed (%d)", ret);
        return ret;
    }

    /* Latch configuration and baseline sensor by setting CMD.CFG (BIT(5)) last */
    ret = mtch6102_write_register(dev, mtch6102_core_CMD, MTCH6102_CMD_CFG);
    if (ret != 0) {
        LOG_ERR("MTCH6102 CMD write failed (%d)", ret);
        return ret;
    }

    /* Poll CMD every 5 ms up to 250 ms for CFG (BIT(5)) to self-clear */
    int64_t deadline = k_uptime_get() + 250;
    uint8_t pending = 0;
    bool cfg_cleared = false;
    do {
        ret = mtch6102_burst_read(dev, mtch6102_core_CMD, &pending, 1);
        if (ret != 0) {
            LOG_ERR("MTCH6102 configuration completion read failed (%d)", ret);
            return ret;
        }
        if ((pending & MTCH6102_CMD_CFG) == 0U) {
            cfg_cleared = true;
            break;
        }
        k_msleep(5);
    } while (k_uptime_get() < deadline);

    if (!cfg_cleared) {
        LOG_ERR("MTCH6102 configuration completion timed out (CMD=0x%02x)", pending);
        return -ETIMEDOUT;
    }

    /* Re-assert active MODE as in mtch6102_start_locked() */
    ret = mtch6102_write_register(dev, mtch6102_core_MODE, mode);
    if (ret != 0) {
        return ret;
    }

    return 0;
}

/**
 * Probe for MTCH6102 firmware ID (0x00..0x03) and check against the expected
 * family/application IDs (0x02, minor, 0x00, 0x12) from mtch6102_probe().
 */
static bool mtch6102_try_bus(const struct device *dev, const struct gpio_dt_spec *scl,
                             uint8_t core[4])
{
    const struct mtch6102_config *cfg = dev->config;
    struct mtch6102_data *data = dev->data;

    data->active_scl = scl;
    bb_bus_recover(&cfg->sda_gpio, scl);

    if (mtch6102_burst_read(dev, mtch6102_core_FWMajor, core, 4) != 0) {
        return false;
    }

    if (core[0] == 0x02U && core[2] == 0x00U && core[3] == 0x12U) {
        return true;
    }

    LOG_WRN("MTCH6102 unexpected ID bytes on pin %d: %02x %02x %02x %02x",
            scl->pin, core[0], core[1], core[2], core[3]);
    return (core[0] != 0x00U && core[0] != 0xFFU);
}

static void mtch6102_probe_cb(struct k_work *work)
{
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct mtch6102_data *data = CONTAINER_OF(dwork, struct mtch6102_data, probe_work);
    const struct device *dev = data->dev;
    const struct mtch6102_config *cfg = dev->config;

    if (data->present || data->suspended || data->fold_sleeping) {
        return;
    }

    /* Ensure VPERIPH (+3V0) rail is enabled before probing */
#if DT_NODE_EXISTS(DT_NODELABEL(vperiph_pwr))
    const struct device *ext_power = DEVICE_DT_GET(DT_NODELABEL(vperiph_pwr));
    if (device_is_ready(ext_power) && ext_power_get(ext_power) <= 0) {
        LOG_INF("MTCH6102: Enabling VPERIPH power rail");
        ext_power_enable(ext_power);
        k_msleep(50);
    }
#endif

    data->probe_count++;
    uint8_t core[4] = {0};
    const char *bus_label = "MOD2_SPI_CS (J3-6)";
    bool found = mtch6102_try_bus(dev, &cfg->scl_gpio, core);

    if (!found && cfg->alt_scl_gpio.port != NULL) {
        bus_label = "I2C_SCL (J3-7)";
        found = mtch6102_try_bus(dev, &cfg->alt_scl_gpio, core);
    }

    if (!found) {
        data->active_scl = &cfg->scl_gpio;
        int sda_lvl = bb_sda_read(&cfg->sda_gpio);
        int scl_lvl = bb_scl_read(&cfg->scl_gpio);
        int alt_scl_lvl = cfg->alt_scl_gpio.port ? bb_scl_read(&cfg->alt_scl_gpio) : -1;
        int int_raw = gpio_pin_get_raw(cfg->int_gpio.port, cfg->int_gpio.pin);

        LOG_WRN("MTCH6102 probe #%u: no ACK at 0x%02x (SDA=%d SCL_J3_6=%d SCL_J3_7=%d INT_RAW=%d)",
                data->probe_count, cfg->i2c_addr, sda_lvl, scl_lvl, alt_scl_lvl, int_raw);

        k_work_reschedule(&data->probe_work, K_MSEC(MTCH6102_PROBE_INTERVAL_MS));
        return;
    }

    LOG_INF("MTCH6102 detected on %s! ID=%02x %02x %02x %02x, configuring %ux%u matrix",
            bus_label, core[0], core[1], core[2], core[3],
            cfg->rx_channels, cfg->tx_channels);

    int rc = mtch6102_configure_chip(dev);
    if (rc < 0) {
        LOG_ERR("MTCH6102 configuration failed (%d), will retry", rc);
        k_work_reschedule(&data->probe_work, K_MSEC(MTCH6102_PROBE_INTERVAL_MS));
        return;
    }

    data->present = true;
    K_SPINLOCK(&g_trackpad_lock) {
        g_trackpad_present = true;
        g_trackpad_suspended = false;
    }

    if (!data->cb_added) {
        gpio_init_callback(&data->int_gpio_cb, mtch6102_gpio_isr, BIT(cfg->int_gpio.pin));
        if (gpio_add_callback(cfg->int_gpio.port, &data->int_gpio_cb) == 0) {
            data->cb_added = true;
        }
    }
    if (data->cb_added && !data->irq_configured) {
        if (gpio_pin_interrupt_configure_dt(&cfg->int_gpio, GPIO_INT_EDGE_FALLING) == 0) {
            data->irq_configured = true;
        }
    }

    LOG_INF("MTCH6102 trackpad ready (INT_RAW=%d)",
            gpio_pin_get_raw(cfg->int_gpio.port, cfg->int_gpio.pin));

    /* Perform initial read to clear any pending INT assertion, then sleep until touch IRQ */
    k_work_reschedule(&data->work, K_MSEC(10));
}

static void mtch6102_configure_bus_gpios(const struct mtch6102_config *cfg)
{
    gpio_pin_configure(cfg->sda_gpio.port, cfg->sda_gpio.pin,
                       GPIO_INPUT | GPIO_OUTPUT_HIGH | GPIO_OPEN_DRAIN | GPIO_PULL_UP);
    gpio_pin_configure(cfg->scl_gpio.port, cfg->scl_gpio.pin,
                       GPIO_INPUT | GPIO_OUTPUT_HIGH | GPIO_OPEN_DRAIN | GPIO_PULL_UP);
    if (cfg->alt_scl_gpio.port != NULL && gpio_is_ready_dt(&cfg->alt_scl_gpio)) {
        gpio_pin_configure(cfg->alt_scl_gpio.port, cfg->alt_scl_gpio.pin,
                           GPIO_INPUT | GPIO_OUTPUT_HIGH | GPIO_OPEN_DRAIN | GPIO_PULL_UP);
    }
    gpio_pin_configure(cfg->int_gpio.port, cfg->int_gpio.pin, GPIO_INPUT | GPIO_PULL_UP);
}

#if IS_ENABLED(CONFIG_PM_DEVICE)
static int mtch6102_pm_action(const struct device *dev, enum pm_device_action action)
{
    const struct mtch6102_config *cfg = dev->config;
    struct mtch6102_data *data = dev->data;

    switch (action) {
    case PM_DEVICE_ACTION_SUSPEND:
        data->suspended = true;
        if (data->irq_configured) {
            gpio_pin_interrupt_configure_dt(&cfg->int_gpio, GPIO_INT_DISABLE);
            data->irq_configured = false;
        }
        k_work_cancel_delayable(&data->work);
        k_work_cancel_delayable(&data->probe_work);
        k_work_cancel_delayable(&data->click_release_work);

        if (data->holding_button) {
            data->holding_button = false;
            input_report_key(dev, INPUT_BTN_0, 0, true, K_NO_WAIT);
        }

        K_SPINLOCK(&g_trackpad_lock) {
            g_trackpad_touched = false;
            g_trackpad_present = false;
            g_trackpad_suspended = true;
        }

        /* Place controller into <500 nA Standby (MODE=0x00) before VPERIPH shuts off */
        if (data->present) {
            (void)mtch6102_write_register(dev, mtch6102_core_MODE, MTCH6102_MODE_STANDBY);
            data->present = false;
        }
        data->prev_touch = false;
        data->has_frame = false;

        /* Disconnect pull-ups so unpowered VPERIPH rail is not back-powered via ESD diodes */
        gpio_pin_configure(cfg->sda_gpio.port, cfg->sda_gpio.pin, GPIO_DISCONNECTED);
        gpio_pin_configure(cfg->scl_gpio.port, cfg->scl_gpio.pin, GPIO_DISCONNECTED);
        if (cfg->alt_scl_gpio.port != NULL && gpio_is_ready_dt(&cfg->alt_scl_gpio)) {
            gpio_pin_configure(cfg->alt_scl_gpio.port, cfg->alt_scl_gpio.pin, GPIO_DISCONNECTED);
        }
        gpio_pin_configure(cfg->int_gpio.port, cfg->int_gpio.pin, GPIO_DISCONNECTED);
        return 0;

    case PM_DEVICE_ACTION_RESUME:
        mtch6102_configure_bus_gpios(cfg);
        data->suspended = false;
        data->probe_count = 0;
        K_SPINLOCK(&g_trackpad_lock) {
            g_trackpad_suspended = false;
        }
        k_work_reschedule(&data->probe_work, K_MSEC(60));
        return 0;

    default:
        return -ENOTSUP;
    }
}
#endif /* IS_ENABLED(CONFIG_PM_DEVICE) */

static int mtch6102_init(const struct device *dev)
{
    const struct mtch6102_config *cfg = dev->config;
    struct mtch6102_data *data = dev->data;

    data->dev = dev;
    g_trackpad_dev = dev;
    data->active_scl = &cfg->scl_gpio;
    k_work_init_delayable(&data->work, mtch6102_work_cb);
    k_work_init_delayable(&data->click_release_work, mtch6102_click_release_cb);
    k_work_init_delayable(&data->probe_work, mtch6102_probe_cb);

    if (!gpio_is_ready_dt(&cfg->sda_gpio) ||
        !gpio_is_ready_dt(&cfg->scl_gpio) ||
        !gpio_is_ready_dt(&cfg->int_gpio)) {
        LOG_ERR("MTCH6102 GPIOs not ready");
        return -ENODEV;
    }

    mtch6102_configure_bus_gpios(cfg);

    /* Schedule initial probe after VPERIPH and MTCH6102 finish power-on reset */
    k_work_reschedule(&data->probe_work, K_MSEC(250));
    return 0;
}

#define MTCH6102_INIT_PRIORITY 90

#define MTCH6102_DEFINE(inst)                                                                      \
    static const struct mtch6102_config mtch6102_config_##inst = {                                 \
        .i2c_addr = DT_INST_PROP_OR(inst, i2c_addr, 0x25),                                         \
        .sda_gpio = GPIO_DT_SPEC_INST_GET(inst, sda_gpios),                                        \
        .scl_gpio = GPIO_DT_SPEC_INST_GET(inst, scl_gpios),                                        \
        .alt_scl_gpio = GPIO_DT_SPEC_INST_GET_OR(inst, alt_scl_gpios, {0}),                        \
        .int_gpio = GPIO_DT_SPEC_INST_GET(inst, int_gpios),                                        \
        .rx_channels = DT_INST_PROP_OR(inst, rx_channels, 4),                                      \
        .tx_channels = DT_INST_PROP_OR(inst, tx_channels, 9),                                      \
        .sensitivity = DT_INST_PROP_OR(inst, sensitivity, 2),                                      \
        .tap_to_click = DT_INST_PROP(inst, tap_to_click),                                          \
        .scroll_only = DT_INST_PROP(inst, scroll_only),                                            \
        .swap_xy = DT_INST_PROP(inst, swap_xy),                                                    \
        .invert_x = DT_INST_PROP(inst, invert_x),                                                  \
        .invert_y = DT_INST_PROP(inst, invert_y),                                                  \
    };                                                                                             \
    static struct mtch6102_data mtch6102_data_##inst;                                              \
    PM_DEVICE_DT_INST_DEFINE(inst, mtch6102_pm_action);                                            \
    DEVICE_DT_INST_DEFINE(inst, mtch6102_init, PM_DEVICE_DT_INST_GET(inst),                        \
                          &mtch6102_data_##inst, &mtch6102_config_##inst, POST_KERNEL,             \
                          MTCH6102_INIT_PRIORITY, NULL);

DT_INST_FOREACH_STATUS_OKAY(MTCH6102_DEFINE)

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#undef DT_DRV_COMPAT
#define DT_DRV_COMPAT walarc_input_processor_volume

#include <drivers/input_processor.h>
#include <dt-bindings/zmk/keys.h>
#include <zmk/events/keycode_state_changed.h>
#include <zmk/keymap.h>

#define WALARC_SECONDARY_LAYER 2

static bool g_media_horiz_locked;
static int16_t g_media_abs_x;
static int16_t g_media_abs_y;
static int16_t g_media_vol_rem;

static void tap_consumer_key(uint32_t keycode)
{
    int64_t ts = k_uptime_get();
    raise_zmk_keycode_state_changed_from_encoded(keycode, true, ts);
    raise_zmk_keycode_state_changed_from_encoded(keycode, false, ts);
}

static int volume_slider_handle_event(const struct device *dev, struct input_event *event,
                                      uint32_t param1, uint32_t param2,
                                      struct zmk_input_processor_state *state)
{
    ARG_UNUSED(dev);
    ARG_UNUSED(param2);
    ARG_UNUSED(state);

    /* Always allow button release events through so a drag never gets stuck if layer 2 is released first */
    if (event->type == INPUT_EV_KEY && event->value == 0) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    /* Swallow all right-trackpad events silently while Tetris mode is active */
    if (zmk_keymap_layer_active(WALARC_TETRIS_LAYER)) {
        event->value = 0;
        event->type = 0;
        event->code = 0;
        event->sync = false;
        return ZMK_INPUT_PROC_STOP;
    }

    /* When SECONDARY layer (layer 2) is active, pass all events through as a normal trackpad */
    if (zmk_keymap_layer_active(WALARC_SECONDARY_LAYER)) {
        return ZMK_INPUT_PROC_CONTINUE;
    }

    if (event->type == INPUT_EV_MSC && event->code == INPUT_MSC_SCAN) {
        switch (event->value) {
        case WALARC_TP_EV_TOUCH_START:
            g_media_horiz_locked = false;
            g_media_abs_x = 0;
            g_media_abs_y = 0;
            g_media_vol_rem = 0;
            break;
        case WALARC_TP_EV_TAP:
            tap_consumer_key(C_PP);
            break;
        case WALARC_TP_EV_SWIPE_RIGHT:
            g_media_horiz_locked = true;
            g_media_vol_rem = 0;
            tap_consumer_key(C_NEXT);
            break;
        case WALARC_TP_EV_SWIPE_LEFT:
            g_media_horiz_locked = true;
            g_media_vol_rem = 0;
            tap_consumer_key(C_PREV);
            break;
        default:
            break;
        }
    } else if (event->type == INPUT_EV_REL && event->code == INPUT_REL_X) {
        int16_t ax = (event->value < 0) ? (int16_t)(-event->value) : (int16_t)event->value;
        g_media_abs_x += ax;
        if (!g_media_horiz_locked && g_media_abs_x >= 16 && g_media_abs_x > g_media_abs_y) {
            g_media_horiz_locked = true;
            g_media_vol_rem = 0;
        }
    } else if (event->type == INPUT_EV_REL && event->code == INPUT_REL_Y) {
        int16_t ay = (event->value < 0) ? (int16_t)(-event->value) : (int16_t)event->value;
        g_media_abs_y += ay;

        if (!g_media_horiz_locked) {
            int16_t div = (param1 > 0U) ? (int16_t)param1 : 48;
            int16_t total = (int16_t)event->value + g_media_vol_rem;
            int16_t steps = total / div;
            g_media_vol_rem = total - (steps * div);

            if (steps < 0) {
                int16_t count = (-steps > 3) ? 3 : -steps;
                for (int16_t i = 0; i < count; i++) {
                    tap_consumer_key(C_VOL_UP);
                }
            } else if (steps > 0) {
                int16_t count = (steps > 3) ? 3 : steps;
                for (int16_t i = 0; i < count; i++) {
                    tap_consumer_key(C_VOL_DN);
                }
            }
        }
    }

    /*
     * ZMK's filter_with_input_config() in input_listener.c returns 0 (CONTINUE)
     * instead of ZMK_INPUT_PROC_STOP when override->process_next is false.
     * Neutralize the event in-place so no mouse movement or clicks are emitted.
     */
    event->value = 0;
    event->type = 0;
    event->code = 0;
    event->sync = false;

    return ZMK_INPUT_PROC_STOP;
}

static const struct zmk_input_processor_driver_api volume_slider_driver_api = {
    .handle_event = volume_slider_handle_event,
};

#define VOLUME_SLIDER_INST(n)                                                                      \
    DEVICE_DT_INST_DEFINE(n, NULL, NULL, NULL, NULL, POST_KERNEL,                                  \
                          CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &volume_slider_driver_api);

DT_INST_FOREACH_STATUS_OKAY(VOLUME_SLIDER_INST)
#endif
