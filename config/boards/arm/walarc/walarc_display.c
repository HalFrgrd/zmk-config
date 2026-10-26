/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 */

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <lvgl.h>

#include <zmk/battery.h>
#include <zmk/display.h>
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
#include <zmk/usb.h>
#endif

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/endpoints_types.h>
#include <zmk/keymap.h>
#else
#include <zmk/split/bluetooth/peripheral.h>
#endif

lv_obj_t *zmk_display_status_screen(void);

__attribute__((weak)) void walarc_trackpad_get_touch_state(bool *touched, uint16_t *x, uint16_t *y,
                                                           uint16_t *max_x, uint16_t *max_y) {
    *touched = false;
    *x = 0;
    *y = 0;
    *max_x = 192;
    *max_y = 512;
}

#define TOUCH_CIRCLE_R 5

/* Physical LS011B7DH03 panel dimensions (landscape scanlines) */
#define PANEL_W 160
#define PANEL_H 68

/* Logical portrait dimensions */
#define PORTRAIT_W 68
#define PORTRAIT_H 160

#define CANVAS_COLOR_FORMAT LV_COLOR_FORMAT_L8
#define PORTRAIT_BUF_SIZE                                                                          \
    LV_CANVAS_BUF_SIZE(PORTRAIT_W, PORTRAIT_H, LV_COLOR_FORMAT_GET_BPP(CANVAS_COLOR_FORMAT),       \
                       LV_DRAW_BUF_STRIDE_ALIGN)
#define SCREEN_BUF_SIZE                                                                            \
    LV_CANVAS_BUF_SIZE(PANEL_W, PANEL_H, LV_COLOR_FORMAT_GET_BPP(CANVAS_COLOR_FORMAT),             \
                       LV_DRAW_BUF_STRIDE_ALIGN)

/*
 * Rotation direction: LV_DISPLAY_ROTATION_270 matches nice!view portrait orientation.
 * Change to LV_DISPLAY_ROTATION_90 if the display is mounted 180 degrees opposite.
 */
#define WALARC_PORTRAIT_ROTATION LV_DISPLAY_ROTATION_270

/* Black text (COLOR_FG) on white reflective background (COLOR_BG) */
#define COLOR_BG (IS_ENABLED(CONFIG_ZMK_DISPLAY_INVERT) ? lv_color_white() : lv_color_black())
#define COLOR_FG (IS_ENABLED(CONFIG_ZMK_DISPLAY_INVERT) ? lv_color_black() : lv_color_white())

static uint8_t cbuf_portrait[PORTRAIT_BUF_SIZE];
static uint8_t cbuf_screen[SCREEN_BUF_SIZE];

static lv_obj_t *portrait_canvas;
static lv_obj_t *screen_canvas;

struct walarc_ui_state {
    uint8_t battery_pct;
    bool usb_powered;
    bool touch_active;
    uint8_t touch_cx;
    uint8_t touch_cy;
#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    enum zmk_transport transport;
    int ble_profile_idx;
    bool ble_connected;
    bool ble_open;
    bool usb_ready;
    uint8_t layer_idx;
    char layer_name[16];
#else
    bool periph_connected;
#endif
};

static struct walarc_ui_state current_state;
static bool state_initialized = false;

static void init_rect_dsc(lv_draw_rect_dsc_t *rect_dsc, lv_color_t bg_color) {
    lv_draw_rect_dsc_init(rect_dsc);
    rect_dsc->bg_color = bg_color;
    rect_dsc->bg_opa = LV_OPA_COVER;
}

static void init_line_dsc(lv_draw_line_dsc_t *line_dsc, lv_color_t color, uint8_t width) {
    lv_draw_line_dsc_init(line_dsc);
    line_dsc->color = color;
    line_dsc->width = width;
}

static void init_label_dsc(lv_draw_label_dsc_t *label_dsc, lv_color_t color, const lv_font_t *font,
                           lv_text_align_t align) {
    lv_draw_label_dsc_init(label_dsc);
    label_dsc->color = color;
    label_dsc->font = font;
    label_dsc->align = align;
}

static void canvas_draw_rect(lv_obj_t *canvas, lv_coord_t x, lv_coord_t y, lv_coord_t w,
                             lv_coord_t h, lv_draw_rect_dsc_t *draw_dsc) {
    lv_layer_t layer;
    lv_canvas_init_layer(canvas, &layer);

    lv_area_t coords = {x, y, x + w - 1, y + h - 1};
    lv_draw_rect(&layer, draw_dsc, &coords);

    lv_canvas_finish_layer(canvas, &layer);
}

static void canvas_draw_line(lv_obj_t *canvas, const lv_point_t points[], uint32_t point_cnt,
                             lv_draw_line_dsc_t *draw_dsc) {
    lv_layer_t layer;
    lv_canvas_init_layer(canvas, &layer);

    for (uint32_t i = 1; i < point_cnt; ++i) {
        draw_dsc->p1.x = points[i - 1].x;
        draw_dsc->p1.y = points[i - 1].y;
        draw_dsc->p2.x = points[i].x;
        draw_dsc->p2.y = points[i].y;
        lv_draw_line(&layer, draw_dsc);
    }

    lv_canvas_finish_layer(canvas, &layer);
}

static void canvas_draw_text(lv_obj_t *canvas, lv_coord_t x, lv_coord_t y, lv_coord_t max_w,
                             lv_draw_label_dsc_t *draw_dsc, const char *txt) {
    lv_layer_t layer;
    lv_canvas_init_layer(canvas, &layer);

    draw_dsc->text = txt;
    lv_area_t coords = {x, y, x + max_w - 1, y + 32};
    lv_draw_label(&layer, draw_dsc, &coords);

    lv_canvas_finish_layer(canvas, &layer);
}

static void flush_portrait_to_screen(void) {
    const uint8_t *src = lv_canvas_get_draw_buf(portrait_canvas)->data;
    uint8_t *dst = lv_canvas_get_draw_buf(screen_canvas)->data;

    const uint32_t src_stride = lv_draw_buf_width_to_stride(PORTRAIT_W, CANVAS_COLOR_FORMAT);
    const uint32_t dst_stride = lv_draw_buf_width_to_stride(PANEL_W, CANVAS_COLOR_FORMAT);

    lv_draw_sw_rotate(src, dst, PORTRAIT_W, PORTRAIT_H, src_stride, dst_stride,
                      WALARC_PORTRAIT_ROTATION, CANVAS_COLOR_FORMAT);
    lv_obj_invalidate(screen_canvas);
}

static void draw_hline(int y, int x1, int x2, uint8_t width) {
    lv_draw_line_dsc_t line_dsc;
    init_line_dsc(&line_dsc, COLOR_FG, width);
    lv_point_t pts[2] = {{x1, y}, {x2, y}};
    canvas_draw_line(portrait_canvas, pts, 2, &line_dsc);
}

static void draw_battery_section(const struct walarc_ui_state *st) {
    lv_draw_rect_dsc_t fg_rect;
    lv_draw_rect_dsc_t bg_rect;
    init_rect_dsc(&fg_rect, COLOR_FG);
    init_rect_dsc(&bg_rect, COLOR_BG);

    /* Battery outline: 42x16 body centered at x=11..52, y=8..23, plus 3x8 nub at x=53..55 */
    const int bx = 11;
    const int by = 8;
    const int bw = 42;
    const int bh = 16;

    canvas_draw_rect(portrait_canvas, bx, by, bw, bh, &fg_rect);
    canvas_draw_rect(portrait_canvas, bx + 2, by + 2, bw - 4, bh - 4, &bg_rect);
    canvas_draw_rect(portrait_canvas, bx + bw, by + 4, 3, bh - 8, &fg_rect);

    /* Inner fill proportional to battery_pct (max inner width = bw - 6 = 36 px) */
    uint8_t pct = st->battery_pct > 100 ? 100 : st->battery_pct;
    int fill_w = (pct * (bw - 6)) / 100;
    if (fill_w > 0) {
        canvas_draw_rect(portrait_canvas, bx + 3, by + 3, fill_w, bh - 6, &fg_rect);
    }

    /* Percentage text below battery icon */
    char bat_buf[16];
    if (st->usb_powered) {
        snprintf(bat_buf, sizeof(bat_buf), "%u%%+", pct);
    } else {
        snprintf(bat_buf, sizeof(bat_buf), "%u%%", pct);
    }

    lv_draw_label_dsc_t lbl_dsc;
    init_label_dsc(&lbl_dsc, COLOR_FG, &lv_font_montserrat_16, LV_TEXT_ALIGN_CENTER);
    canvas_draw_text(portrait_canvas, 0, 30, PORTRAIT_W, &lbl_dsc, bat_buf);
}

static void draw_connection_section(const struct walarc_ui_state *st) {
    lv_draw_rect_dsc_t fg_rect;
    lv_draw_rect_dsc_t bg_rect;
    init_rect_dsc(&fg_rect, COLOR_FG);
    init_rect_dsc(&bg_rect, COLOR_BG);

    lv_draw_label_dsc_t lbl_12;
    lv_draw_label_dsc_t lbl_14;
    init_label_dsc(&lbl_12, COLOR_FG, &lv_font_montserrat_12, LV_TEXT_ALIGN_CENTER);
    init_label_dsc(&lbl_14, COLOR_FG, &lv_font_montserrat_14, LV_TEXT_ALIGN_CENTER);

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    if (st->transport == ZMK_TRANSPORT_USB) {
        canvas_draw_text(portrait_canvas, 0, 61, PORTRAIT_W, &lbl_14, "USB");
    } else {
        char ble_title[16];
        const char *state_str = st->ble_connected ? "OK" : (st->ble_open ? "ADV" : "DISC");
        snprintf(ble_title, sizeof(ble_title), "BT%d %s", st->ble_profile_idx + 1, state_str);
        canvas_draw_text(portrait_canvas, 0, 61, PORTRAIT_W, &lbl_14, ble_title);
    }

    /* Draw 5 BLE profile indicator boxes across x=5..63, y=83..97 (each 10x14, 2px gap) */
    for (int i = 0; i < 5; i++) {
        int px = 5 + i * 12;
        int py = 83;
        bool active = (i == st->ble_profile_idx);

        canvas_draw_rect(portrait_canvas, px, py, 10, 14, &fg_rect);
        if (!active) {
            canvas_draw_rect(portrait_canvas, px + 1, py + 1, 8, 12, &bg_rect);
        }

        char num_str[2] = {(char)('1' + i), '\0'};
        lv_draw_label_dsc_t num_dsc;
        init_label_dsc(&num_dsc, active ? COLOR_BG : COLOR_FG, &lv_font_montserrat_12,
                       LV_TEXT_ALIGN_CENTER);
        canvas_draw_text(portrait_canvas, px, py + 1, 10, &num_dsc, num_str);
    }
#else
    canvas_draw_text(portrait_canvas, 0, 61, PORTRAIT_W, &lbl_12, "SPLIT");

    /* Status badge at y=80..98 */
    canvas_draw_rect(portrait_canvas, 6, 80, PORTRAIT_W - 12, 18, &fg_rect);
    if (st->periph_connected) {
        lv_draw_label_dsc_t inv_dsc;
        init_label_dsc(&inv_dsc, COLOR_BG, &lv_font_montserrat_12, LV_TEXT_ALIGN_CENTER);
        canvas_draw_text(portrait_canvas, 6, 82, PORTRAIT_W - 12, &inv_dsc, "LINKED");
    } else {
        canvas_draw_rect(portrait_canvas, 7, 81, PORTRAIT_W - 14, 16, &bg_rect);
        canvas_draw_text(portrait_canvas, 6, 82, PORTRAIT_W - 12, &lbl_12, "SEARCH");
    }
#endif
}

static void draw_layer_section(const struct walarc_ui_state *st) {
    lv_draw_rect_dsc_t fg_rect;
    init_rect_dsc(&fg_rect, COLOR_FG);

    lv_draw_label_dsc_t cap_dsc;
    init_label_dsc(&cap_dsc, COLOR_FG, &lv_font_montserrat_12, LV_TEXT_ALIGN_CENTER);

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    canvas_draw_text(portrait_canvas, 0, 114, PORTRAIT_W, &cap_dsc, "LAYER");

    /* Badge at bottom for active layer name (y=131..152) */
    canvas_draw_rect(portrait_canvas, 2, 131, PORTRAIT_W - 4, 21, &fg_rect);

    lv_draw_label_dsc_t layer_dsc;
    init_label_dsc(&layer_dsc, COLOR_BG, &lv_font_montserrat_12, LV_TEXT_ALIGN_CENTER);
    canvas_draw_text(portrait_canvas, 2, 135, PORTRAIT_W - 4, &layer_dsc, st->layer_name);
#else
    canvas_draw_text(portrait_canvas, 0, 114, PORTRAIT_W, &cap_dsc, "ROLE");

    canvas_draw_rect(portrait_canvas, 2, 131, PORTRAIT_W - 4, 21, &fg_rect);

    lv_draw_label_dsc_t role_dsc;
    init_label_dsc(&role_dsc, COLOR_BG, &lv_font_montserrat_12, LV_TEXT_ALIGN_CENTER);
    canvas_draw_text(portrait_canvas, 2, 135, PORTRAIT_W - 4, &role_dsc, "RIGHT");
#endif
}

static void draw_touch_circle(int cx, int cy) {
    uint8_t *buf = lv_canvas_get_draw_buf(portrait_canvas)->data;
    const uint32_t stride = lv_draw_buf_width_to_stride(PORTRAIT_W, CANVAS_COLOR_FORMAT);
    const uint8_t fg_byte = buf[0] ^ 0xFFU;

    /* Crisp 11x11 circle (outer radius 5, 2px ring outline: 8 < r^2 <= 27) */
    for (int dy = -TOUCH_CIRCLE_R; dy <= TOUCH_CIRCLE_R; dy++) {
        int py = cy + dy;
        if (py < 0 || py >= PORTRAIT_H) {
            continue;
        }
        for (int dx = -TOUCH_CIRCLE_R; dx <= TOUCH_CIRCLE_R; dx++) {
            int px = cx + dx;
            if (px < 0 || px >= PORTRAIT_W) {
                continue;
            }
            int d2 = dx * dx + dy * dy;
            if (d2 > 8 && d2 <= 27) {
                buf[py * stride + px] = fg_byte;
            }
        }
    }
}

static void render_portrait_screen(const struct walarc_ui_state *st) {
    /* Fill entire portrait canvas with background */
    lv_canvas_fill_bg(portrait_canvas, COLOR_BG, LV_OPA_COVER);

    if (st->touch_active) {
        draw_touch_circle(st->touch_cx, st->touch_cy);
    } else {
        /* Section 1: Battery */
        draw_battery_section(st);
        draw_hline(53, 4, PORTRAIT_W - 5, 1);

        /* Section 2: Connection / Output status */
        draw_connection_section(st);
        draw_hline(107, 4, PORTRAIT_W - 5, 1);

        /* Section 3: Keymap Layer */
        draw_layer_section(st);
    }

    /* Rotate portrait canvas into 160x68 screen canvas */
    flush_portrait_to_screen();
}

static void collect_ui_state(struct walarc_ui_state *st) {
    memset(st, 0, sizeof(*st));

    bool touched = false;
    uint16_t tx = 0;
    uint16_t ty = 0;
    uint16_t max_x = 192;
    uint16_t max_y = 512;
    walarc_trackpad_get_touch_state(&touched, &tx, &ty, &max_x, &max_y);

    if (touched) {
        if (max_x == 0) {
            max_x = 192;
        }
        if (max_y == 0) {
            max_y = 512;
        }
        if (tx > max_x) {
            tx = max_x;
        }
        if (ty > max_y) {
            ty = max_y;
        }
        const int span_x = (PORTRAIT_W - 1) - (2 * TOUCH_CIRCLE_R);
        const int span_y = (PORTRAIT_H - 1) - (2 * TOUCH_CIRCLE_R);

        st->touch_active = true;
        st->touch_cx = (uint8_t)(TOUCH_CIRCLE_R + ((uint32_t)tx * span_x) / max_x);
        st->touch_cy = (uint8_t)(TOUCH_CIRCLE_R + ((uint32_t)ty * span_y) / max_y);
    }

    st->battery_pct = zmk_battery_state_of_charge();
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
    st->usb_powered = zmk_usb_is_powered();
#endif

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    struct zmk_endpoint_instance ep = zmk_endpoint_get_selected();
    st->transport = ep.transport;
    st->ble_profile_idx = zmk_ble_active_profile_index();
    st->ble_connected = zmk_ble_active_profile_is_connected();
    st->ble_open = zmk_ble_active_profile_is_open();
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
    st->usb_ready = zmk_usb_is_hid_ready();
#endif

    st->layer_idx = zmk_keymap_highest_layer_active();
    const char *raw_name = zmk_keymap_layer_name(zmk_keymap_layer_index_to_id(st->layer_idx));
    if (raw_name && raw_name[0] != '\0') {
        size_t i = 0;
        for (; raw_name[i] != '\0' && i < sizeof(st->layer_name) - 1; i++) {
            st->layer_name[i] = (char)toupper((unsigned char)raw_name[i]);
        }
        st->layer_name[i] = '\0';
        /* Shorten "SECONDARY" to "SECOND" so it fits cleanly inside 64px width */
        if (strcmp(st->layer_name, "SECONDARY") == 0) {
            strcpy(st->layer_name, "SECOND");
        }
    } else {
        snprintf(st->layer_name, sizeof(st->layer_name), "L%u", st->layer_idx);
    }
#else
    st->periph_connected = zmk_split_bt_peripheral_is_connected();
#endif
}

static void status_timer_cb(lv_timer_t *timer) {
    ARG_UNUSED(timer);
    struct walarc_ui_state next_state;
    collect_ui_state(&next_state);

    if (!state_initialized || memcmp(&next_state, &current_state, sizeof(next_state)) != 0) {
        current_state = next_state;
        state_initialized = true;
        render_portrait_screen(&current_state);
    }
}

lv_obj_t *zmk_display_status_screen(void) {
    lv_obj_t *screen = lv_obj_create(NULL);

    /* Offscreen 68x160 portrait canvas for drawing */
    portrait_canvas = lv_canvas_create(NULL);
    lv_canvas_set_buffer(portrait_canvas, cbuf_portrait, PORTRAIT_W, PORTRAIT_H,
                         CANVAS_COLOR_FORMAT);

    /* On-screen 160x68 canvas matching physical LS011B7DH03 geometry */
    screen_canvas = lv_canvas_create(screen);
    lv_canvas_set_buffer(screen_canvas, cbuf_screen, PANEL_W, PANEL_H, CANVAS_COLOR_FORMAT);
    lv_obj_set_pos(screen_canvas, 0, 0);
    lv_obj_set_size(screen_canvas, PANEL_W, PANEL_H);

    /* Initial render */
    status_timer_cb(NULL);

    /* Poll state changes on the LVGL display thread every 30 ms (~33 Hz) */
    lv_timer_create(status_timer_cb, 30, NULL);

    return screen;
}
