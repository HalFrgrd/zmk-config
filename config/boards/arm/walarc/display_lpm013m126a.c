/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT jdi_lpm013m126a

#include <zephyr/logging/log.h>
LOG_MODULE_REGISTER(lpm013m126a, CONFIG_DISPLAY_LOG_LEVEL);

#include <string.h>
#include <zephyr/device.h>
#include <zephyr/drivers/display.h>
#include <zephyr/init.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/kernel.h>

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

#define LPM013M126A_PANEL_WIDTH     DT_INST_PROP(0, width)
#define LPM013M126A_PANEL_HEIGHT    DT_INST_PROP(0, height)
#define LPM013M126A_PIXELS_PER_BYTE 8U
#define LPM013M126A_BYTES_PER_ROW   ((LPM013M126A_PANEL_WIDTH) / (LPM013M126A_PIXELS_PER_BYTE))

/*
 * LPM013M126A Protocol Commands (MSB first):
 * Mode bits (M0..M5, AG9, AG8) in first byte:
 *   M0: Mode flag (1 = Data update, 0 = Command / No update)
 *   M1: COM inversion flag (toggled periodically or per frame)
 *   M2: All clear flag (1 = Clear mode, 0 = Normal)
 *   M3..M4: Data-bit control (M3=0, M4=1 for 1-bit B/W mode)
 *   M5: 0
 *   AG9..AG8: 0 for 176 gate lines
 *
 * Single Line Update (1-bit): 0x88 | (vcom ? 0x40 : 0x00) | ((line >> 8) & 0x03)
 * Followed by (line & 0xFF), row data (22 bytes), and 2 dummy bytes (16 clocks).
 *
 * All Clear:                  0x20 | (vcom ? 0x40 : 0x00)
 * Followed by 1 dummy byte (total 16 clocks: 6 mode + 10 transfer).
 *
 * No Update (VCOM toggle):    0x00 | (vcom ? 0x40 : 0x00)
 * Followed by 1 dummy byte (total 16 clocks: 6 mode + 10 transfer).
 */
#define LPM013M126A_CMD_UPDATE_4BIT  0x90
#define LPM013M126A_CMD_UPDATE_1BIT  0x88
#define LPM013M126A_CMD_ALL_CLEAR    0x20
#define LPM013M126A_CMD_NO_UPDATE    0x00
#define LPM013M126A_VCOM_BIT         0x40

#define LPM013M126A_BYTES_PER_ROW_4BIT ((LPM013M126A_PANEL_WIDTH) / 2) /* 88 bytes */

struct lpm013m126a_data {
    const struct device *dev;
    struct k_mutex lock;
#if DT_INST_PROP(0, serial_vcom_inversion)
    struct k_work_delayable vcom_work;
#endif
    bool vcom_state;
    enum display_pixel_format pixel_format;
    /* Static buffers to avoid thread stack allocation for EasyDMA */
    uint8_t tx_header[2];
    uint8_t tx_dummy[2];
    uint8_t tx_cmd[2];
    uint8_t tx_line_buf[LPM013M126A_BYTES_PER_ROW_4BIT];
};

struct lpm013m126a_config {
    struct spi_dt_spec bus;
#if DT_INST_NODE_HAS_PROP(0, disp_en_gpios)
    struct gpio_dt_spec disp_en_gpio;
#endif
#if DT_INST_NODE_HAS_PROP(0, extcomin_gpios)
    struct gpio_dt_spec extcomin_gpio;
#endif
    int serial_vcom_int;
};

#if DT_INST_PROP(0, serial_vcom_inversion)
static void lpm013m126a_vcom_work_handler(struct k_work *work)
{
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct lpm013m126a_data *data = CONTAINER_OF(dwork, struct lpm013m126a_data, vcom_work);
    const struct device *dev = data->dev;
    const struct lpm013m126a_config *config = dev->config;

    if (k_mutex_lock(&data->lock, K_MSEC(10)) == 0) {
        data->vcom_state = !data->vcom_state;
        data->tx_cmd[0] = LPM013M126A_CMD_NO_UPDATE | (data->vcom_state ? LPM013M126A_VCOM_BIT : 0);
        data->tx_cmd[1] = 0x00;

        struct spi_buf buf = {
            .buf = data->tx_cmd,
            .len = sizeof(data->tx_cmd),
        };
        struct spi_buf_set set = {
            .buffers = &buf,
            .count = 1,
        };

        spi_write_dt(&config->bus, &set);
        k_busy_wait(6);
        k_mutex_unlock(&data->lock);
    }

    k_work_reschedule(&data->vcom_work, K_MSEC(config->serial_vcom_int));
}
#endif

static int __maybe_unused lpm013m126a_clear(const struct device *dev)
{
    const struct lpm013m126a_config *config = dev->config;
    struct lpm013m126a_data *data = dev->data;
    int err = 0;

    k_mutex_lock(&data->lock, K_FOREVER);
    data->tx_cmd[0] = LPM013M126A_CMD_ALL_CLEAR | (data->vcom_state ? LPM013M126A_VCOM_BIT : 0);
    data->tx_cmd[1] = 0x00;

    struct spi_buf buf = {
        .buf = data->tx_cmd,
        .len = sizeof(data->tx_cmd),
    };
    struct spi_buf_set set = {
        .buffers = &buf,
        .count = 1,
    };

    err = spi_write_dt(&config->bus, &set);
    k_busy_wait(6);
    k_mutex_unlock(&data->lock);

    return err;
}

static int lpm013m126a_update_display(const struct device *dev,
                                      uint16_t start_line,
                                      uint16_t num_lines,
                                      const uint8_t *data)
{
    const struct lpm013m126a_config *config = dev->config;
    struct lpm013m126a_data *dev_data = dev->data;
    int err = 0;

    k_mutex_lock(&dev_data->lock, K_FOREVER);

    dev_data->vcom_state = !dev_data->vcom_state;
    uint8_t vcom_flag = dev_data->vcom_state ? LPM013M126A_VCOM_BIT : 0;

    for (uint16_t line = start_line; line < start_line + num_lines; line++) {
        dev_data->tx_header[0] = (uint8_t)(LPM013M126A_CMD_UPDATE_1BIT | vcom_flag | ((line >> 8) & 0x03));
        dev_data->tx_header[1] = (uint8_t)(line & 0xFF);

        struct spi_buf bufs[3] = {
            { .buf = dev_data->tx_header, .len = sizeof(dev_data->tx_header) },
            { .buf = (void *)data, .len = LPM013M126A_BYTES_PER_ROW },
            { .buf = dev_data->tx_dummy, .len = sizeof(dev_data->tx_dummy) },
        };
        struct spi_buf_set line_set = {
            .buffers = bufs,
            .count = 3,
        };

        err |= spi_write_dt(&config->bus, &line_set);
        k_busy_wait(6);
        data += LPM013M126A_BYTES_PER_ROW;
    }

    k_mutex_unlock(&dev_data->lock);

    return err;
}

static int lpm013m126a_update_display_color(const struct device *dev,
                                            uint16_t start_line,
                                            uint16_t num_lines,
                                            const uint16_t *src_pixels,
                                            uint16_t pitch)
{
    const struct lpm013m126a_config *config = dev->config;
    struct lpm013m126a_data *dev_data = dev->data;
    int err = 0;

    k_mutex_lock(&dev_data->lock, K_FOREVER);

    dev_data->vcom_state = !dev_data->vcom_state;
    uint8_t vcom_flag = dev_data->vcom_state ? LPM013M126A_VCOM_BIT : 0;

    for (uint16_t line = start_line; line < start_line + num_lines; line++) {
        dev_data->tx_header[0] = (uint8_t)(LPM013M126A_CMD_UPDATE_4BIT | vcom_flag | ((line >> 8) & 0x03));
        dev_data->tx_header[1] = (uint8_t)(line & 0xFF);

        for (int i = 0; i < LPM013M126A_PANEL_WIDTH; i += 2) {
            uint16_t c0 = src_pixels[i];
            uint16_t c1 = src_pixels[i + 1];

            /* Threshold RGB565 into binary color bits */
            uint8_t r0 = ((c0 >> 11) & 0x1F) >= 8 ? 1 : 0;
            uint8_t g0 = ((c0 >> 5) & 0x3F) >= 16 ? 1 : 0;
            uint8_t b0 = (c0 & 0x1F) >= 8 ? 1 : 0;

            uint8_t r1 = ((c1 >> 11) & 0x1F) >= 8 ? 1 : 0;
            uint8_t g1 = ((c1 >> 5) & 0x3F) >= 16 ? 1 : 0;
            uint8_t b1 = (c1 & 0x1F) >= 8 ? 1 : 0;

            uint8_t p0 = (r0 << 7) | (g0 << 6) | (b0 << 5);
            uint8_t p1 = (r1 << 3) | (g1 << 2) | (b1 << 1);

            dev_data->tx_line_buf[i / 2] = p0 | p1;
        }

        struct spi_buf bufs[3] = {
            { .buf = dev_data->tx_header, .len = sizeof(dev_data->tx_header) },
            { .buf = dev_data->tx_line_buf, .len = LPM013M126A_BYTES_PER_ROW_4BIT },
            { .buf = dev_data->tx_dummy, .len = sizeof(dev_data->tx_dummy) },
        };
        struct spi_buf_set line_set = {
            .buffers = bufs,
            .count = 3,
        };

        err |= spi_write_dt(&config->bus, &line_set);
        k_busy_wait(6);
        src_pixels += pitch;
    }

    k_mutex_unlock(&dev_data->lock);

    return err;
}

static int lpm013m126a_blanking_off(const struct device *dev)
{
    struct lpm013m126a_data *data = dev->data;
#if DT_INST_PROP(0, serial_vcom_inversion)
    const struct lpm013m126a_config *config = dev->config;
    k_work_reschedule(&data->vcom_work, K_MSEC(config->serial_vcom_int));
#endif
#if DT_INST_NODE_HAS_PROP(0, disp_en_gpios)
    const struct lpm013m126a_config *config = dev->config;
    return gpio_pin_set_dt(&config->disp_en_gpio, 1);
#else
    ARG_UNUSED(data);
    return 0;
#endif
}

static int lpm013m126a_blanking_on(const struct device *dev)
{
    struct lpm013m126a_data *data = dev->data;
#if DT_INST_PROP(0, serial_vcom_inversion)
    k_work_cancel_delayable(&data->vcom_work);
#endif
#if DT_INST_NODE_HAS_PROP(0, disp_en_gpios)
    const struct lpm013m126a_config *config = dev->config;
    return gpio_pin_set_dt(&config->disp_en_gpio, 0);
#else
    ARG_UNUSED(data);
    return 0;
#endif
}

static int lpm013m126a_write(const struct device *dev, const uint16_t x,
                             const uint16_t y,
                             const struct display_buffer_descriptor *desc,
                             const void *buf)
{
    struct lpm013m126a_data *data = dev->data;

    if (desc->width != LPM013M126A_PANEL_WIDTH) {
        LOG_ERR("Width must be %d", LPM013M126A_PANEL_WIDTH);
        return -EINVAL;
    }

    if ((y + desc->height) > LPM013M126A_PANEL_HEIGHT) {
        LOG_ERR("Height out of bounds: %d + %d > %d", y, desc->height, LPM013M126A_PANEL_HEIGHT);
        return -EINVAL;
    }

    if (x != 0) {
        LOG_ERR("X-coordinate has to be 0");
        return -EINVAL;
    }

    if (data->pixel_format == PIXEL_FORMAT_RGB_565) {
        uint16_t pitch = desc->pitch ? desc->pitch : desc->width;
        return lpm013m126a_update_display_color(dev, y + 1, desc->height, (const uint16_t *)buf, pitch);
    } else {
        return lpm013m126a_update_display(dev, y + 1, desc->height, (const uint8_t *)buf);
    }
}

static void lpm013m126a_get_capabilities(const struct device *dev,
                                         struct display_capabilities *caps)
{
    struct lpm013m126a_data *data = dev->data;
    memset(caps, 0, sizeof(struct display_capabilities));
    caps->x_resolution = LPM013M126A_PANEL_WIDTH;
    caps->y_resolution = LPM013M126A_PANEL_HEIGHT;
    caps->supported_pixel_formats = PIXEL_FORMAT_RGB_565 | PIXEL_FORMAT_MONO01;
    caps->current_pixel_format = data->pixel_format;
    caps->screen_info = SCREEN_INFO_X_ALIGNMENT_WIDTH;
}

static int lpm013m126a_set_pixel_format(const struct device *dev,
                                        const enum display_pixel_format pf)
{
    struct lpm013m126a_data *data = dev->data;
    if (pf == PIXEL_FORMAT_RGB_565 || pf == PIXEL_FORMAT_MONO01) {
        data->pixel_format = pf;
        return 0;
    }
    return -ENOTSUP;
}

static int lpm013m126a_init(const struct device *dev)
{
    const struct lpm013m126a_config *config = dev->config;
    struct lpm013m126a_data *data = dev->data;

    data->dev = dev;
    k_mutex_init(&data->lock);
    data->vcom_state = false;
    data->pixel_format = PIXEL_FORMAT_RGB_565;
    data->tx_dummy[0] = 0x00;
    data->tx_dummy[1] = 0x00;

    if (!spi_is_ready_dt(&config->bus)) {
        LOG_ERR("SPI bus %s not ready", config->bus.bus->name);
        return -ENODEV;
    }

#if DT_INST_NODE_HAS_PROP(0, disp_en_gpios)
    if (config->disp_en_gpio.port != NULL) {
        if (!gpio_is_ready_dt(&config->disp_en_gpio)) {
            LOG_ERR("DISP GPIO not ready");
            return -ENODEV;
        }
        gpio_pin_configure_dt(&config->disp_en_gpio, GPIO_OUTPUT_HIGH);
    }
#endif

#if DT_INST_PROP(0, serial_vcom_inversion)
    k_work_init_delayable(&data->vcom_work, lpm013m126a_vcom_work_handler);
    k_work_schedule(&data->vcom_work, K_MSEC(config->serial_vcom_int));
#endif

    return 0;
}

static struct lpm013m126a_data lpm013m126a_dev_data;

static const struct lpm013m126a_config lpm013m126a_config = {
    .bus = SPI_DT_SPEC_INST_GET(
        0, SPI_OP_MODE_MASTER | SPI_WORD_SET(8) |
           SPI_TRANSFER_MSB, 6),
#if DT_INST_NODE_HAS_PROP(0, disp_en_gpios)
    .disp_en_gpio = GPIO_DT_SPEC_INST_GET(0, disp_en_gpios),
#endif
#if DT_INST_NODE_HAS_PROP(0, extcomin_gpios)
    .extcomin_gpio = GPIO_DT_SPEC_INST_GET(0, extcomin_gpios),
#endif
#if DT_INST_PROP(0, serial_vcom_inversion)
    .serial_vcom_int = DT_INST_PROP(0, serial_vcom_interval),
#endif
};

static DEVICE_API(display, lpm013m126a_driver_api) = {
    .blanking_on = lpm013m126a_blanking_on,
    .blanking_off = lpm013m126a_blanking_off,
    .write = lpm013m126a_write,
    .get_capabilities = lpm013m126a_get_capabilities,
    .set_pixel_format = lpm013m126a_set_pixel_format,
};

DEVICE_DT_INST_DEFINE(0, lpm013m126a_init, NULL, &lpm013m126a_dev_data,
                      &lpm013m126a_config, POST_KERNEL,
                      CONFIG_DISPLAY_INIT_PRIORITY, &lpm013m126a_driver_api);

#endif /* DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) */
