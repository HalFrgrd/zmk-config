/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 *
 * Microchip MTCH6102 Low-Power Projected Capacitive Touchpad Driver
 * Configured for Walarc Module Slot 2 (MOD2 / J3):
 *   - 4 X-channels (RX0..RX3 -> COL_0..COL_3)
 *   - 9 Y-channels (RX4..RX12 -> ROW_0..ROW_8)
 *   - Interrupt on MOD2_GPIO1 (active low, internal pull-up)
 */

#define DT_DRV_COMPAT microchip_mtch6102

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/i2c.h>
#include <zephyr/input/input.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

LOG_MODULE_REGISTER(mtch6102, CONFIG_INPUT_LOG_LEVEL);

/* Core Status & Control Registers */
#define MTCH6102_REG_FWMAJOR          0x00
#define MTCH6102_REG_FWMINOR          0x01
#define MTCH6102_REG_APPID_H          0x02
#define MTCH6102_REG_APPID_L          0x03
#define MTCH6102_REG_CMD              0x04
#define MTCH6102_REG_MODE             0x05

/* Touch & Gesture Output Registers (0x10..0x15) */
#define MTCH6102_REG_TOUCHSTATE       0x10
#define MTCH6102_REG_TOUCHX           0x11
#define MTCH6102_REG_TOUCHY           0x12
#define MTCH6102_REG_TOUCHLSB         0x13
#define MTCH6102_REG_GESTURESTATE     0x14
#define MTCH6102_REG_GESTUREDIAG      0x15

/* Sensor Configuration Registers */
#define MTCH6102_REG_NUM_X_CHANNELS   0x20
#define MTCH6102_REG_NUM_Y_CHANNELS   0x21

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

/* GESTURESTATE Codes (0x14) */
#define MTCH6102_GES_SINGLE_CLICK     0x10
#define MTCH6102_GES_CLICK_AND_HOLD   0x11
#define MTCH6102_GES_DOUBLE_CLICK     0x20
#define MTCH6102_GES_DOWN_SWIPE       0x31
#define MTCH6102_GES_RIGHT_SWIPE      0x41
#define MTCH6102_GES_UP_SWIPE         0x51
#define MTCH6102_GES_LEFT_SWIPE       0x61

#define MTCH6102_CLICK_RELEASE_MS     30
#define MTCH6102_POLL_FALLBACK_MS     5

struct mtch6102_config {
    struct i2c_dt_spec i2c;
    struct gpio_dt_spec int_gpio;
    uint8_t rx_channels;
    uint8_t tx_channels;
    int16_t sensitivity;
    bool tap_to_click;
    bool swap_xy;
    bool invert_x;
    bool invert_y;
};

struct mtch6102_data {
    const struct device *dev;
    struct gpio_callback int_gpio_cb;
    struct k_work_delayable work;
    struct k_work_delayable click_release_work;
    uint16_t prev_x;
    uint16_t prev_y;
    int16_t rem_x;
    int16_t rem_y;
    bool prev_touch;
    bool holding_button;
    bool present;
};

static int mtch6102_wait_cmd_clear(const struct i2c_dt_spec *i2c, uint8_t mask)
{
    for (int i = 0; i < 25; i++) {
        uint8_t cmd_val = 0;
        int rc = i2c_reg_read_byte_dt(i2c, MTCH6102_REG_CMD, &cmd_val);
        if (rc == 0 && (cmd_val & mask) == 0) {
            return 0;
        }
        k_msleep(2);
    }
    return -ETIMEDOUT;
}

static void mtch6102_click_release_cb(struct k_work *work)
{
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct mtch6102_data *data = CONTAINER_OF(dwork, struct mtch6102_data, click_release_work);

    input_report_key(data->dev, INPUT_BTN_0, 0, true, K_NO_WAIT);
}

static void mtch6102_work_cb(struct k_work *work)
{
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct mtch6102_data *data = CONTAINER_OF(dwork, struct mtch6102_data, work);
    const struct device *dev = data->dev;
    const struct mtch6102_config *cfg = dev->config;

    uint8_t buf[5] = {0};
    int rc = i2c_burst_read_dt(&cfg->i2c, MTCH6102_REG_TOUCHSTATE, buf, sizeof(buf));
    if (rc < 0) {
        LOG_DBG("MTCH6102 read failed: %d", rc);
        return;
    }

    uint8_t state = buf[0];
    bool touch = (state & MTCH6102_TOUCHSTATE_TCH) != 0;
    bool gesture = (state & MTCH6102_TOUCHSTATE_GES) != 0;

    uint16_t raw_x = ((uint16_t)buf[1] << 4) | ((buf[3] >> 4) & 0x0F);
    uint16_t raw_y = ((uint16_t)buf[2] << 4) | (buf[3] & 0x0F);
    uint8_t ges_code = buf[4];

    if (touch) {
        if (data->prev_touch) {
            int16_t dx = (int16_t)raw_x - (int16_t)data->prev_x;
            int16_t dy = (int16_t)raw_y - (int16_t)data->prev_y;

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

            if (rel_x != 0 || rel_y != 0) {
                input_report_rel(dev, INPUT_REL_X, rel_x, false, K_NO_WAIT);
                input_report_rel(dev, INPUT_REL_Y, rel_y, true, K_NO_WAIT);
            }
        } else {
            data->rem_x = 0;
            data->rem_y = 0;
        }

        data->prev_x = raw_x;
        data->prev_y = raw_y;
        data->prev_touch = true;
    } else {
        data->prev_touch = false;
        data->rem_x = 0;
        data->rem_y = 0;

        if (data->holding_button) {
            data->holding_button = false;
            input_report_key(dev, INPUT_BTN_0, 0, true, K_NO_WAIT);
        }
    }

    if (cfg->tap_to_click && gesture) {
        switch (ges_code) {
        case MTCH6102_GES_SINGLE_CLICK:
        case MTCH6102_GES_DOUBLE_CLICK:
            input_report_key(dev, INPUT_BTN_0, 1, true, K_NO_WAIT);
            k_work_reschedule(&data->click_release_work, K_MSEC(MTCH6102_CLICK_RELEASE_MS));
            break;
        case MTCH6102_GES_CLICK_AND_HOLD:
            if (!data->holding_button) {
                data->holding_button = true;
                input_report_key(dev, INPUT_BTN_0, 1, true, K_NO_WAIT);
            }
            break;
        default:
            break;
        }
    }

    /* If INT pin is still asserted (active low), schedule another read */
    if (gpio_pin_get_dt(&cfg->int_gpio) > 0) {
        k_work_reschedule(&data->work, K_MSEC(MTCH6102_POLL_FALLBACK_MS));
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

static int mtch6102_configure_chip(const struct device *dev)
{
    const struct mtch6102_config *cfg = dev->config;
    int rc;

    /* 1. Enter Standby mode before modifying channel parameters */
    rc = i2c_reg_write_byte_dt(&cfg->i2c, MTCH6102_REG_MODE, MTCH6102_MODE_STANDBY);
    if (rc < 0) {
        return rc;
    }

    /* 2. Configure X (RX0..RX3) and Y (RX4..RX12) channel counts */
    rc = i2c_reg_write_byte_dt(&cfg->i2c, MTCH6102_REG_NUM_X_CHANNELS, cfg->rx_channels);
    if (rc < 0) {
        return rc;
    }

    rc = i2c_reg_write_byte_dt(&cfg->i2c, MTCH6102_REG_NUM_Y_CHANNELS, cfg->tx_channels);
    if (rc < 0) {
        return rc;
    }

    /* 3. Execute CFG command (bit 5) to validate and apply new channel setup */
    rc = i2c_reg_write_byte_dt(&cfg->i2c, MTCH6102_REG_CMD, MTCH6102_CMD_CFG);
    if (rc < 0) {
        return rc;
    }
    mtch6102_wait_cmd_clear(&cfg->i2c, MTCH6102_CMD_CFG);

    /* 4. Force baseline calibration (bit 0) */
    rc = i2c_reg_write_byte_dt(&cfg->i2c, MTCH6102_REG_CMD, MTCH6102_CMD_BS);
    if (rc < 0) {
        return rc;
    }
    mtch6102_wait_cmd_clear(&cfg->i2c, MTCH6102_CMD_BS);

    /* 5. Enter Full mode (Touch + Gesture) or Touch-Only mode */
    uint8_t mode = cfg->tap_to_click ? MTCH6102_MODE_FULL : MTCH6102_MODE_TOUCH_ONLY;
    rc = i2c_reg_write_byte_dt(&cfg->i2c, MTCH6102_REG_MODE, mode);
    if (rc < 0) {
        return rc;
    }

    /* 6. Perform an initial burst read to clear any pending interrupt */
    uint8_t dummy[5];
    (void)i2c_burst_read_dt(&cfg->i2c, MTCH6102_REG_TOUCHSTATE, dummy, sizeof(dummy));

    return 0;
}

static int mtch6102_init(const struct device *dev)
{
    const struct mtch6102_config *cfg = dev->config;
    struct mtch6102_data *data = dev->data;
    int rc;

    data->dev = dev;
    k_work_init_delayable(&data->work, mtch6102_work_cb);
    k_work_init_delayable(&data->click_release_work, mtch6102_click_release_cb);

    if (!i2c_is_ready_dt(&cfg->i2c)) {
        LOG_ERR("I2C bus not ready for MTCH6102");
        return -ENODEV;
    }

    if (!gpio_is_ready_dt(&cfg->int_gpio)) {
        LOG_ERR("INT GPIO not ready for MTCH6102");
        return -ENODEV;
    }

    /* Configure INT pin as input (with pull-up per DT flags) */
    rc = gpio_pin_configure_dt(&cfg->int_gpio, GPIO_INPUT);
    if (rc < 0) {
        LOG_ERR("Failed to configure MTCH6102 INT pin: %d", rc);
        return rc;
    }

    /* Probe MTCH6102 over I2C (retry up to 5 times while VPERIPH rail settles) */
    uint8_t fw_major = 0;
    bool detected = false;
    for (int attempt = 0; attempt < 5; attempt++) {
        rc = i2c_reg_read_byte_dt(&cfg->i2c, MTCH6102_REG_FWMAJOR, &fw_major);
        if (rc == 0) {
            detected = true;
            break;
        }
        k_msleep(10);
    }

    if (!detected) {
        LOG_WRN("MTCH6102 trackpad not detected in Slot 2 (I2C 0x%02x)", cfg->i2c.addr);
        data->present = false;
        return 0;
    }

    data->present = true;
    LOG_INF("MTCH6102 detected (FW major 0x%02x), configuring %dx%d matrix",
            fw_major, cfg->rx_channels, cfg->tx_channels);

    rc = mtch6102_configure_chip(dev);
    if (rc < 0) {
        LOG_ERR("Failed to configure MTCH6102: %d", rc);
        return 0;
    }

    gpio_init_callback(&data->int_gpio_cb, mtch6102_gpio_isr, BIT(cfg->int_gpio.pin));
    rc = gpio_add_callback(cfg->int_gpio.port, &data->int_gpio_cb);
    if (rc < 0) {
        LOG_ERR("Failed to add MTCH6102 GPIO callback: %d", rc);
        return rc;
    }

    rc = gpio_pin_interrupt_configure_dt(&cfg->int_gpio, GPIO_INT_EDGE_TO_ACTIVE);
    if (rc < 0) {
        LOG_ERR("Failed to enable MTCH6102 GPIO interrupt: %d", rc);
        return rc;
    }

    /* If INT is already active low after init, schedule an immediate read */
    if (gpio_pin_get_dt(&cfg->int_gpio) > 0) {
        k_work_reschedule(&data->work, K_MSEC(5));
    }

    return 0;
}

/* Initialize at POST_KERNEL priority 90 (after vperiph_pwr ext-power at 81) */
#define MTCH6102_INIT_PRIORITY 90

#define MTCH6102_DEFINE(inst)                                                                      \
    static const struct mtch6102_config mtch6102_config_##inst = {                                 \
        .i2c = I2C_DT_SPEC_INST_GET(inst),                                                         \
        .int_gpio = GPIO_DT_SPEC_INST_GET(inst, int_gpios),                                        \
        .rx_channels = DT_INST_PROP_OR(inst, rx_channels, 4),                                      \
        .tx_channels = DT_INST_PROP_OR(inst, tx_channels, 9),                                      \
        .sensitivity = DT_INST_PROP_OR(inst, sensitivity, 2),                                      \
        .tap_to_click = DT_INST_PROP(inst, tap_to_click),                                          \
        .swap_xy = DT_INST_PROP(inst, swap_xy),                                                    \
        .invert_x = DT_INST_PROP(inst, invert_x),                                                  \
        .invert_y = DT_INST_PROP(inst, invert_y),                                                  \
    };                                                                                             \
    static struct mtch6102_data mtch6102_data_##inst;                                              \
    DEVICE_DT_INST_DEFINE(inst, mtch6102_init, NULL, &mtch6102_data_##inst,                        \
                          &mtch6102_config_##inst, POST_KERNEL, MTCH6102_INIT_PRIORITY, NULL);

DT_INST_FOREACH_STATUS_OKAY(MTCH6102_DEFINE)
