/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 */

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <lvgl.h>

#include "walarc_pixelfonts.h"
#include "walarc_tetris.h"

#include <zmk/activity.h>
#include <zmk/battery.h>
#include <zmk/display.h>
#include <zmk/event_manager.h>
#include <zmk/events/position_state_changed.h>
#include <drivers/behavior.h>
#include <zmk/behavior.h>
#include <zephyr/sys/iterable_sections.h>
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK)
#include <zmk/usb.h>
#endif

#if IS_ENABLED(CONFIG_ZMK_SPLIT_BLE)
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/sys/byteorder.h>
#endif

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#include <zmk/ble.h>
#include <zmk/endpoints.h>
#include <zmk/endpoints_types.h>
#include <zmk/keymap.h>
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
#include <zmk/split/central.h>
#include <zmk/split/transport/central.h>
#endif
#else
#include <zmk/split/bluetooth/peripheral.h>
#endif

#define WALARC_FOLD_SLEEP_LAYER 6
#define FOLD_RSSI_SLEEP_DBM     (-28)
#define FOLD_RSSI_REARM_DBM     (-32)
#define FOLD_SETTLE_GUARD_MS    1500
#define FOLD_WAKE_COOLDOWN_MS   15000

lv_obj_t *zmk_display_status_screen(void);

__attribute__((weak)) void walarc_trackpad_set_folded_sleep(bool sleep) {
    ARG_UNUSED(sleep);
}

__attribute__((weak)) void walarc_trackpad_get_touch_state(bool *touched, uint16_t *x, uint16_t *y,
                                                           uint16_t *max_x, uint16_t *max_y) {
    *touched = false;
    *x = 0;
    *y = 0;
    *max_x = 208;
    *max_y = 528;
}

__attribute__((weak)) void walarc_trackpad_get_power_info(bool *present, bool *suspended,
                                                          bool *touched, int64_t *last_touch_ms) {
    *present = false;
    *suspended = false;
    *touched = false;
    *last_touch_ms = -100000LL;
}

#define TOUCH_CIRCLE_R 5

/* Touch pointer smoothing parameters (Q8 fixed-point: 256 units = 1 px) */
#define TOUCH_ACTIVE_POLL_MS  10
#define TOUCH_IDLE_POLL_MS    20
#define TOUCH_RELEASE_HOLD_MS 40
#define TOUCH_ALPHA_MIN_Q8    38  /* ~0.15 per 10 ms (~60 ms tau) for slow / resting finger */
#define TOUCH_ALPHA_MAX_Q8    108 /* ~0.42 per 10 ms (~18 ms tau) for fast swipes */
#define TOUCH_FAST_DIST_Q8    (16 << 8)
#define TOUCH_HYST_Q8         156 /* ~0.61 px Schmitt threshold to stop 1-px edge chatter */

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
    bool fold_sleeping;
    uint8_t battery_pct;
    bool usb_powered;
    bool touch_active;
    uint8_t touch_cx;
    uint8_t touch_cy;
    char tp_state[16];
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
    bool split_linked;
    bool split_rssi_valid;
    int8_t split_rssi;
#endif
#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    enum zmk_transport transport;
    int ble_profile_idx;
    bool ble_connected;
    bool ble_open;
    bool usb_ready;
    uint8_t layer_idx;
    char layer_name[16];
    struct walarc_tetris_view tetris;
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

static int measure_pixelfont_text(const GFXfont *font, const char *txt) {
    int width = 0;
    for (size_t i = 0; txt[i] != '\0'; i++) {
        uint8_t c = (uint8_t)txt[i];
        if (c < font->first || c > font->last) {
            continue;
        }
        const GFXglyph *g = &font->glyph[c - font->first];
        if (txt[i + 1] != '\0') {
            width += g->xAdvance;
        } else {
            width += g->xOffset + g->width;
        }
    }
    return width;
}

static void draw_pixelfont_centered(const GFXfont *font, int box_x, int box_w, int top_y,
                                    const char *txt, bool invert) {
    uint8_t *buf = lv_canvas_get_draw_buf(portrait_canvas)->data;
    const uint32_t stride = lv_draw_buf_width_to_stride(PORTRAIT_W, CANVAS_COLOR_FORMAT);
    const uint8_t bg_byte = buf[0];
    const uint8_t fg_byte = bg_byte ^ 0xFFU;
    const uint8_t draw_byte = invert ? bg_byte : fg_byte;

    int text_w = measure_pixelfont_text(font, txt);
    int cursor_x = box_x + (box_w - text_w) / 2;

    /* In PixelFonts, capital letters have yOffset = -cap_height, so baseline = top_y + cap_height */
    int cap_h = -font->glyph['A' - font->first].yOffset;
    int baseline_y = top_y + cap_h;

    for (size_t i = 0; txt[i] != '\0'; i++) {
        uint8_t c = (uint8_t)txt[i];
        if (c < font->first || c > font->last) {
            continue;
        }
        const GFXglyph *g = &font->glyph[c - font->first];
        const uint8_t *bm = &font->bitmap[g->bitmapOffset];
        uint32_t bit_idx = 0;

        for (uint8_t r = 0; r < g->height; r++) {
            int py = baseline_y + g->yOffset + r;
            for (uint8_t col = 0; col < g->width; col++) {
                int px = cursor_x + g->xOffset + col;
                uint8_t b = bm[bit_idx >> 3];
                if ((b & (0x80U >> (bit_idx & 7U))) != 0U) {
                    if (px >= 0 && px < PORTRAIT_W && py >= 0 && py < PORTRAIT_H) {
                        buf[py * stride + px] = draw_byte;
                    }
                }
                bit_idx++;
            }
        }
        cursor_x += g->xAdvance;
    }
}

static void portrait_circle_to_screen_rows(int cx, int32_t *y1, int32_t *y2) {
    int p_x1 = cx - TOUCH_CIRCLE_R;
    int p_x2 = cx + TOUCH_CIRCLE_R;
    if (p_x1 < 0) {
        p_x1 = 0;
    }
    if (p_x2 >= PORTRAIT_W) {
        p_x2 = PORTRAIT_W - 1;
    }

    if (WALARC_PORTRAIT_ROTATION == LV_DISPLAY_ROTATION_270) {
        *y1 = p_x1;
        *y2 = p_x2;
    } else {
        *y1 = (PORTRAIT_W - 1) - p_x2;
        *y2 = (PORTRAIT_W - 1) - p_x1;
    }
}

static void flush_portrait_to_screen(bool partial_touch, uint8_t prev_cx, uint8_t next_cx) {
    const uint8_t *src = lv_canvas_get_draw_buf(portrait_canvas)->data;
    uint8_t *dst = lv_canvas_get_draw_buf(screen_canvas)->data;

    const uint32_t src_stride = lv_draw_buf_width_to_stride(PORTRAIT_W, CANVAS_COLOR_FORMAT);
    const uint32_t dst_stride = lv_draw_buf_width_to_stride(PANEL_W, CANVAS_COLOR_FORMAT);

    lv_draw_sw_rotate(src, dst, PORTRAIT_W, PORTRAIT_H, src_stride, dst_stride,
                      WALARC_PORTRAIT_ROTATION, CANVAS_COLOR_FORMAT);

    if (partial_touch) {
        int32_t old_y1, old_y2, new_y1, new_y2;
        portrait_circle_to_screen_rows(prev_cx, &old_y1, &old_y2);
        portrait_circle_to_screen_rows(next_cx, &new_y1, &new_y2);

        int32_t min_y1 = (old_y1 < new_y1) ? old_y1 : new_y1;
        int32_t max_y2 = (old_y2 > new_y2) ? old_y2 : new_y2;
        int32_t gap = ((old_y1 > new_y1) ? old_y1 : new_y1) -
                      ((old_y2 < new_y2) ? old_y2 : new_y2) - 1;

        if (gap <= 6) {
            lv_area_t dirty = {0, min_y1, PANEL_W - 1, max_y2};
            lv_obj_invalidate_area(screen_canvas, &dirty);
        } else {
            lv_area_t old_dirty = {0, old_y1, PANEL_W - 1, old_y2};
            lv_area_t new_dirty = {0, new_y1, PANEL_W - 1, new_y2};
            lv_obj_invalidate_area(screen_canvas, &old_dirty);
            lv_obj_invalidate_area(screen_canvas, &new_dirty);
        }
    } else {
        lv_obj_invalidate(screen_canvas);
    }

    lv_timer_t *refr = lv_display_get_refr_timer(NULL);
    if (refr != NULL) {
        lv_timer_ready(refr);
    }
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

    /* Percentage text below battery icon (17px tall semibold PixelFont) */
    char bat_buf[16];
    if (st->usb_powered) {
        snprintf(bat_buf, sizeof(bat_buf), "%u%%+", pct);
    } else {
        snprintf(bat_buf, sizeof(bat_buf), "%u%%", pct);
    }

    draw_pixelfont_centered(&pixelfont_17x7_semibold, 0, PORTRAIT_W, 29, bat_buf, false);
}

static void draw_connection_section(const struct walarc_ui_state *st) {
    lv_draw_rect_dsc_t fg_rect;
    lv_draw_rect_dsc_t bg_rect;
    init_rect_dsc(&fg_rect, COLOR_FG);
    init_rect_dsc(&bg_rect, COLOR_BG);

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    if (st->transport == ZMK_TRANSPORT_USB) {
        draw_pixelfont_centered(&pixelfont_13x7_semibold, 0, PORTRAIT_W, 60, "USB", false);
    } else {
        char ble_title[24];
        const char *state_str = st->ble_connected ? "OK" : (st->ble_open ? "ADV" : "DISC");
        snprintf(ble_title, sizeof(ble_title), "BT%d %s", st->ble_profile_idx + 1, state_str);
        draw_pixelfont_centered(&pixelfont_13x7_semibold, 0, PORTRAIT_W, 60, ble_title, false);
    }
#else
    draw_pixelfont_centered(&pixelfont_13x7_semibold, 0, PORTRAIT_W, 60, "SPLIT", false);
#endif

#if IS_ENABLED(CONFIG_ZMK_SPLIT)
    /* Split link RSSI badge at y=80..99 */
    canvas_draw_rect(portrait_canvas, 4, 80, PORTRAIT_W - 8, 19, &fg_rect);
    if (st->split_linked) {
        char rssi_buf[12];
        if (st->split_rssi_valid) {
            snprintf(rssi_buf, sizeof(rssi_buf), "%ddBm", (int)st->split_rssi);
        } else {
            snprintf(rssi_buf, sizeof(rssi_buf), "--dBm");
        }
        draw_pixelfont_centered(&pixelfont_13x7_semibold, 4, PORTRAIT_W - 8, 83, rssi_buf, true);
    } else {
        canvas_draw_rect(portrait_canvas, 5, 81, PORTRAIT_W - 10, 17, &bg_rect);
        draw_pixelfont_centered(&pixelfont_13x7_semibold, 4, PORTRAIT_W - 8, 83, "NO CONN", false);
    }
#endif
}

static void draw_layer_section(const struct walarc_ui_state *st) {
    lv_draw_rect_dsc_t fg_rect;
    init_rect_dsc(&fg_rect, COLOR_FG);

    /* Trackpad state line in place of the former LAYER / ROLE heading */
    draw_pixelfont_centered(&pixelfont_11x5_thin, 0, PORTRAIT_W, 114, st->tp_state, false);

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    /* Badge at bottom for active layer name (y=131..152) */
    canvas_draw_rect(portrait_canvas, 2, 131, PORTRAIT_W - 4, 21, &fg_rect);
    draw_pixelfont_centered(&pixelfont_13x7_semibold, 2, PORTRAIT_W - 4, 135, st->layer_name, true);
#else
    canvas_draw_rect(portrait_canvas, 2, 131, PORTRAIT_W - 4, 21, &fg_rect);
    draw_pixelfont_centered(&pixelfont_13x7_semibold, 2, PORTRAIT_W - 4, 135, "RIGHT", true);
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

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
static void fill_pbuf_rect(uint8_t *buf, uint32_t stride, int x, int y, int w, int h, uint8_t val) {
    for (int dy = 0; dy < h; dy++) {
        int py = y + dy;
        if (py < 0 || py >= PORTRAIT_H) {
            continue;
        }
        for (int dx = 0; dx < w; dx++) {
            int px = x + dx;
            if (px >= 0 && px < PORTRAIT_W) {
                buf[py * stride + px] = val;
            }
        }
    }
}

static void draw_tet_cell(uint8_t *buf, uint32_t stride, int c, int r, uint8_t fg, uint8_t bg,
                          bool ghost) {
    if (c < 0 || c >= 10 || r < 0 || r >= 20) {
        return;
    }
    int bx = 4 + c * 6;
    int by = 36 + r * 6;
    if (ghost) {
        for (int i = 0; i < 5; i++) {
            buf[by * stride + bx + i] = fg;
            buf[(by + 4) * stride + bx + i] = fg;
            buf[(by + i) * stride + bx] = fg;
            buf[(by + i) * stride + bx + 4] = fg;
        }
    } else {
        fill_pbuf_rect(buf, stride, bx, by, 5, 5, fg);
        buf[(by + 2) * stride + bx + 2] = bg;
    }
}

static void draw_tetris_screen(const struct walarc_tetris_view *t) {
    uint8_t *buf = lv_canvas_get_draw_buf(portrait_canvas)->data;
    const uint32_t stride = lv_draw_buf_width_to_stride(PORTRAIT_W, CANVAS_COLOR_FORMAT);
    const uint8_t bg = buf[0];
    const uint8_t fg = bg ^ 0xFFU;

    char txt[12];
    snprintf(txt, sizeof(txt), "%u", (unsigned)t->score);
    draw_pixelfont_centered(&pixelfont_11x5_thin, 2, 42, 4, txt, false);
    snprintf(txt, sizeof(txt), "LV%u", (unsigned)t->level);
    draw_pixelfont_centered(&pixelfont_11x5_thin, 2, 42, 19, txt, false);

    /* Next piece preview box (x=46..65, y=5..24) */
    fill_pbuf_rect(buf, stride, 46, 5, 20, 20, fg);
    fill_pbuf_rect(buf, stride, 47, 6, 18, 18, bg);
    uint16_t nm = walarc_tetris_piece_mask(t->next_piece, 0);
    int nx = (t->next_piece <= 1U) ? 48 : 50;
    int ny = (t->next_piece == 0U) ? 9 : 11;
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            if (nm & (0x8000U >> (r * 4 + c))) {
                fill_pbuf_rect(buf, stride, nx + c * 4, ny + r * 4, 3, 3, fg);
            }
        }
    }

    /* 10x20 Well border: interior is x=4..63 (60px), y=36..155 (120px) */
    fill_pbuf_rect(buf, stride, 2, 35, 64, 1, fg);
    fill_pbuf_rect(buf, stride, 2, 35, 2, 123, fg);
    fill_pbuf_rect(buf, stride, 64, 35, 2, 123, fg);
    fill_pbuf_rect(buf, stride, 2, 156, 64, 2, fg);

    for (int r = 0; r < 20; r++) {
        uint16_t row = t->rows[r];
        for (int c = 0; c < 10; c++) {
            if (row & (1U << c)) {
                draw_tet_cell(buf, stride, c, r, fg, bg, false);
            }
        }
    }

    if (!t->game_over) {
        uint16_t pm = walarc_tetris_piece_mask(t->piece, t->rot);
        if (t->ghost_y > t->py) {
            for (int r = 0; r < 4; r++) {
                for (int c = 0; c < 4; c++) {
                    if (pm & (0x8000U >> (r * 4 + c))) {
                        draw_tet_cell(buf, stride, t->px + c, t->ghost_y + r, fg, bg, true);
                    }
                }
            }
        }
        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < 4; c++) {
                if (pm & (0x8000U >> (r * 4 + c))) {
                    draw_tet_cell(buf, stride, t->px + c, t->py + r, fg, bg, false);
                }
            }
        }
    } else {
        fill_pbuf_rect(buf, stride, 6, 75, 56, 42, fg);
        fill_pbuf_rect(buf, stride, 8, 77, 52, 38, bg);
        draw_pixelfont_centered(&pixelfont_13x7_semibold, 8, 52, 82, "OVER", false);
        draw_pixelfont_centered(&pixelfont_11x5_thin, 8, 52, 100, "ENTER", false);
    }
}
#endif

static void draw_folded_sleep_screen(void) {
    uint8_t *buf = lv_canvas_get_draw_buf(portrait_canvas)->data;
    const uint32_t stride = lv_draw_buf_width_to_stride(PORTRAIT_W, CANVAS_COLOR_FORMAT);
    const uint8_t fg = buf[0] ^ 0xFFU;

    /* Crescent moon icon: outer circle R=20 at (36, 48) minus inner circle R=17 at (45, 41) */
    for (int py = 26; py <= 70; py++) {
        for (int px = 14; px <= 58; px++) {
            int dx1 = px - 36;
            int dy1 = py - 48;
            int dx2 = px - 45;
            int dy2 = py - 41;
            if ((dx1 * dx1 + dy1 * dy1) <= 400 && (dx2 * dx2 + dy2 * dy2) > 289) {
                buf[py * stride + px] = fg;
            }
        }
    }

    draw_pixelfont_centered(&pixelfont_13x7_semibold, 0, PORTRAIT_W, 88, "PRESS", false);
    draw_pixelfont_centered(&pixelfont_13x7_semibold, 0, PORTRAIT_W, 107, "ANY KEY", false);
    draw_pixelfont_centered(&pixelfont_13x7_semibold, 0, PORTRAIT_W, 126, "TO WAKE", false);
}

static void render_portrait_screen(const struct walarc_ui_state *st, bool partial_touch,
                                   uint8_t prev_cx) {
    /* Fill entire portrait canvas with background */
    lv_canvas_fill_bg(portrait_canvas, COLOR_BG, LV_OPA_COVER);

    if (st->fold_sleeping) {
        draw_folded_sleep_screen();
        flush_portrait_to_screen(false, 0, 0);
        return;
    }

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    if (st->tetris.active) {
        draw_tetris_screen(&st->tetris);
        flush_portrait_to_screen(false, 0, 0);
        return;
    }
#endif

    if (st->touch_active) {
        draw_touch_circle(st->touch_cx, st->touch_cy);
    } else {
        /* Section 1: Battery */
        draw_battery_section(st);
        draw_hline(53, 4, PORTRAIT_W - 5, 1);

        /* Section 2: Connection / Output status */
        draw_connection_section(st);
        draw_hline(107, 4, PORTRAIT_W - 5, 1);

        /* Section 3: Trackpad state + Keymap Layer / Role badge */
        draw_layer_section(st);
    }

    /* Rotate portrait canvas into 160x68 screen canvas */
    flush_portrait_to_screen(partial_touch, prev_cx, st->touch_cx);
}

struct touch_smoother {
    bool active;
    int32_t x_q8;
    int32_t y_q8;
    int32_t target_x_q8;
    int32_t target_y_q8;
    uint8_t disp_cx;
    uint8_t disp_cy;
    int64_t last_step_ms;
    int64_t last_seen_touch_ms;
};

static struct touch_smoother g_smoother;

static uint8_t quantize_hysteresis_q8(int32_t pos_q8, uint8_t prev_px, uint8_t min_px,
                                      uint8_t max_px) {
    int32_t prev_q8 = (int32_t)prev_px << 8;
    int32_t diff = pos_q8 - prev_q8;
    if (diff > -TOUCH_HYST_Q8 && diff < TOUCH_HYST_Q8) {
        return prev_px;
    }

    int32_t px = (pos_q8 + 128) >> 8;
    if (px < min_px) {
        px = min_px;
    } else if (px > max_px) {
        px = max_px;
    }
    return (uint8_t)px;
}

static void update_smoothed_touch(struct walarc_ui_state *st) {
    bool touched = false;
    uint16_t tx = 0;
    uint16_t ty = 0;
    uint16_t max_x = 208;
    uint16_t max_y = 528;
    walarc_trackpad_get_touch_state(&touched, &tx, &ty, &max_x, &max_y);

    const uint8_t min_cx = TOUCH_CIRCLE_R;
    const uint8_t max_cx = (PORTRAIT_W - 1) - TOUCH_CIRCLE_R;
    const uint8_t min_cy = TOUCH_CIRCLE_R;
    const uint8_t max_cy = (PORTRAIT_H - 1) - TOUCH_CIRCLE_R;
    const int32_t span_x = max_cx - min_cx;
    const int32_t span_y = max_cy - min_cy;

    int64_t now_ms = k_uptime_get();

    if (touched) {
        if (max_x == 0) {
            max_x = 208;
        }
        if (max_y == 0) {
            max_y = 528;
        }
        if (tx > max_x) {
            tx = max_x;
        }
        if (ty > max_y) {
            ty = max_y;
        }

        int32_t target_x_q8 = ((int32_t)min_cx << 8) +
                              (((int32_t)tx * (span_x << 8) + (max_x / 2)) / max_x);
        int32_t target_y_q8 = ((int32_t)min_cy << 8) +
                              (((int32_t)ty * (span_y << 8) + (max_y / 2)) / max_y);

        g_smoother.target_x_q8 = target_x_q8;
        g_smoother.target_y_q8 = target_y_q8;
        g_smoother.last_seen_touch_ms = now_ms;

        if (!g_smoother.active) {
            g_smoother.active = true;
            g_smoother.x_q8 = target_x_q8;
            g_smoother.y_q8 = target_y_q8;
            g_smoother.disp_cx = (uint8_t)((target_x_q8 + 128) >> 8);
            g_smoother.disp_cy = (uint8_t)((target_y_q8 + 128) >> 8);
            g_smoother.last_step_ms = now_ms;

            st->touch_active = true;
            st->touch_cx = g_smoother.disp_cx;
            st->touch_cy = g_smoother.disp_cy;
            return;
        }
    } else {
        if (!g_smoother.active) {
            return;
        }
        if ((now_ms - g_smoother.last_seen_touch_ms) > TOUCH_RELEASE_HOLD_MS) {
            g_smoother.active = false;
            return;
        }
    }

    int32_t dt_ms = (int32_t)(now_ms - g_smoother.last_step_ms);
    if (dt_ms > 0) {
        int steps = dt_ms / TOUCH_ACTIVE_POLL_MS;
        if (steps < 1) {
            steps = 1;
        } else if (steps > 6) {
            steps = 6;
        }
        g_smoother.last_step_ms = now_ms;

        for (int s = 0; s < steps; s++) {
            int32_t err_x = g_smoother.target_x_q8 - g_smoother.x_q8;
            int32_t err_y = g_smoother.target_y_q8 - g_smoother.y_q8;
            int32_t abs_x = (err_x < 0) ? -err_x : err_x;
            int32_t abs_y = (err_y < 0) ? -err_y : err_y;
            int32_t dist_q8 =
                (abs_x > abs_y) ? (abs_x + (abs_y >> 1)) : (abs_y + (abs_x >> 1));

            int32_t alpha = TOUCH_ALPHA_MIN_Q8;
            if (dist_q8 >= TOUCH_FAST_DIST_Q8) {
                alpha = TOUCH_ALPHA_MAX_Q8;
            } else if (dist_q8 > 0) {
                alpha += ((TOUCH_ALPHA_MAX_Q8 - TOUCH_ALPHA_MIN_Q8) * dist_q8) /
                         TOUCH_FAST_DIST_Q8;
            }

            int32_t step_x = (err_x * alpha) >> 8;
            if (step_x == 0 && err_x != 0) {
                step_x = (err_x > 0) ? 1 : -1;
            }
            int32_t step_y = (err_y * alpha) >> 8;
            if (step_y == 0 && err_y != 0) {
                step_y = (err_y > 0) ? 1 : -1;
            }

            g_smoother.x_q8 += step_x;
            g_smoother.y_q8 += step_y;
        }

        g_smoother.disp_cx =
            quantize_hysteresis_q8(g_smoother.x_q8, g_smoother.disp_cx, min_cx, max_cx);
        g_smoother.disp_cy =
            quantize_hysteresis_q8(g_smoother.y_q8, g_smoother.disp_cy, min_cy, max_cy);
    }

    st->touch_active = true;
    st->touch_cx = g_smoother.disp_cx;
    st->touch_cy = g_smoother.disp_cy;
}

/* MTCH6102 IDLETIMEOUT (16 frames) cooldown window after lift-off */
#define TP_COOLDOWN_MS   800
#define TP_SLEEP_IDLE_MS 30000

static void collect_trackpad_state_label(char *buf, size_t len) {
    bool present = false;
    bool suspended = false;
    bool raw_touched = false;
    int64_t last_touch_ms = -100000LL;
    walarc_trackpad_get_power_info(&present, &suspended, &raw_touched, &last_touch_ms);

    enum zmk_activity_state act = zmk_activity_get_state();
    int64_t since_touch_ms = k_uptime_get() - last_touch_ms;

    const char *label;
    if (suspended || act == ZMK_ACTIVITY_SLEEP) {
        label = "DEEP SLEEP";
    } else if (!present) {
        label = "PROBING";
    } else if (raw_touched) {
        label = "50Hz";
    } else if (since_touch_ms <= TP_COOLDOWN_MS) {
        label = "COOLDOWN";
    } else if (act == ZMK_ACTIVITY_IDLE && since_touch_ms > TP_SLEEP_IDLE_MS) {
        label = "SLEEP";
    } else {
        label = "20Hz";
    }

    snprintf(buf, len, "%s", label);
}

#if IS_ENABLED(CONFIG_ZMK_SPLIT_BLE)
#define SPLIT_RSSI_POLL_MS 2000

struct split_rssi_ctx {
    uint8_t target_role;
    uint16_t handle;
    bool found;
};

static void find_split_conn_cb(struct bt_conn *conn, void *user_data) {
    struct split_rssi_ctx *ctx = user_data;
    if (ctx->found) {
        return;
    }
    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) == 0 && info.state == BT_CONN_STATE_CONNECTED &&
        info.role == ctx->target_role && bt_hci_get_conn_handle(conn, &ctx->handle) == 0) {
        ctx->found = true;
    }
}

static bool read_split_ble_rssi(int8_t *rssi_out) {
    struct split_rssi_ctx ctx = {
        .target_role = IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL) ? BT_CONN_ROLE_CENTRAL
                                                                 : BT_CONN_ROLE_PERIPHERAL,
        .handle = 0,
        .found = false,
    };
    bt_conn_foreach(BT_CONN_TYPE_LE, find_split_conn_cb, &ctx);
    if (!ctx.found) {
        return false;
    }

    struct net_buf *buf =
        bt_hci_cmd_create(BT_HCI_OP_READ_RSSI, sizeof(struct bt_hci_cp_read_rssi));
    if (!buf) {
        return false;
    }
    struct bt_hci_cp_read_rssi *cp = net_buf_add(buf, sizeof(*cp));
    cp->handle = sys_cpu_to_le16(ctx.handle);

    struct net_buf *rsp = NULL;
    int err = bt_hci_cmd_send_sync(BT_HCI_OP_READ_RSSI, buf, &rsp);
    if (err != 0 || rsp == NULL) {
        if (rsp != NULL) {
            net_buf_unref(rsp);
        }
        return false;
    }

    struct bt_hci_rp_read_rssi *rp = (struct bt_hci_rp_read_rssi *)rsp->data;
    bool ok = (rp->status == 0 && rp->rssi != 127);
    if (ok) {
        *rssi_out = rp->rssi;
    }
    net_buf_unref(rsp);
    return ok;
}

static void update_split_rssi(struct walarc_ui_state *st) {
    static int64_t last_poll_ms = -SPLIT_RSSI_POLL_MS;
    static bool cached_valid = false;
    static int8_t cached_rssi = 0;

    if (!st->split_linked) {
        cached_valid = false;
        last_poll_ms = -SPLIT_RSSI_POLL_MS;
        return;
    }

    int64_t now = k_uptime_get();
    int64_t interval = cached_valid ? SPLIT_RSSI_POLL_MS : 200;
    if ((now - last_poll_ms) >= interval) {
        last_poll_ms = now;
        int8_t val = 0;
        if (read_split_ble_rssi(&val)) {
            cached_rssi = val;
            cached_valid = true;
        }
    }

    st->split_rssi_valid = cached_valid;
    st->split_rssi = cached_rssi;
}
#endif

static bool g_fold_sleeping;
static bool g_fold_rearmed = true;
static int64_t g_fold_entered_ms;
static int64_t g_fold_cooldown_until_ms;

static void walarc_set_folded_sleep(bool sleep, bool sync_peer) {
    if (g_fold_sleeping == sleep) {
        return;
    }

    int64_t now = k_uptime_get();
    g_fold_sleeping = sleep;
    if (sleep) {
        g_fold_entered_ms = now;
    } else {
        g_fold_rearmed = false;
        g_fold_cooldown_until_ms = now + FOLD_WAKE_COOLDOWN_MS;
    }

    walarc_trackpad_set_folded_sleep(sleep);

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    if (sleep) {
        zmk_keymap_layer_activate(WALARC_FOLD_SLEEP_LAYER, false);
    } else {
        zmk_keymap_layer_deactivate(WALARC_FOLD_SLEEP_LAYER, false);
    }
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
    if (sync_peer) {
        struct zmk_behavior_binding binding = {
            .behavior_dev = "walarc_fold",
            .param1 = sleep ? 1U : 0U,
        };
        struct zmk_behavior_binding_event ev = {.position = 0, .timestamp = now};
        (void)zmk_split_central_invoke_behavior(0, &binding, ev, true);
    }
#endif
#else
    ARG_UNUSED(sync_peer);
#endif
}

static int fold_behavior_pressed(struct zmk_behavior_binding *binding,
                                 struct zmk_behavior_binding_event event) {
    ARG_UNUSED(event);
    walarc_set_folded_sleep(binding->param1 != 0U, false);
    return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api fold_behavior_api = {
    .binding_pressed = fold_behavior_pressed,
};

DEVICE_DEFINE(walarc_fold_dev, "walarc_fold", NULL, NULL, NULL, NULL, POST_KERNEL,
              CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &fold_behavior_api);

static const STRUCT_SECTION_ITERABLE(zmk_behavior_ref, zmk_behavior_walarc_fold) = {
    .device = DEVICE_GET(walarc_fold_dev),
};

static int fold_wake_listener(const zmk_event_t *eh) {
    const struct zmk_position_state_changed *ev = as_zmk_position_state_changed(eh);
    if (ev != NULL && ev->state && g_fold_sleeping) {
        if ((k_uptime_get() - g_fold_entered_ms) >= FOLD_SETTLE_GUARD_MS) {
            walarc_set_folded_sleep(false, true);
        }
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(walarc_fold_wake, fold_wake_listener);
ZMK_SUBSCRIPTION(walarc_fold_wake, zmk_position_state_changed);

static void collect_ui_state(struct walarc_ui_state *st) {
    memset(st, 0, sizeof(*st));

    if (g_fold_sleeping) {
        st->fold_sleeping = true;
        return;
    }

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    walarc_tetris_tick_and_view(&st->tetris);
    if (st->tetris.active) {
        return;
    }
#endif

    update_smoothed_touch(st);
    collect_trackpad_state_label(st->tp_state, sizeof(st->tp_state));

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
#if IS_ENABLED(CONFIG_ZMK_SPLIT)
    STRUCT_SECTION_FOREACH(zmk_split_transport_central, t) {
        if (t->api->get_status &&
            t->api->get_status().connections !=
                ZMK_SPLIT_TRANSPORT_CONNECTIONS_STATUS_DISCONNECTED) {
            st->split_linked = true;
            break;
        }
    }
#endif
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
    st->split_linked = zmk_split_bt_peripheral_is_connected();
#endif

#if IS_ENABLED(CONFIG_ZMK_SPLIT_BLE)
    update_split_rssi(st);
#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    if (st->split_linked && st->split_rssi_valid) {
        int64_t now = k_uptime_get();
        if (!g_fold_rearmed &&
            (st->split_rssi <= FOLD_RSSI_REARM_DBM || now >= g_fold_cooldown_until_ms)) {
            g_fold_rearmed = true;
        }
        if (g_fold_rearmed && now >= g_fold_cooldown_until_ms &&
            st->split_rssi > FOLD_RSSI_SLEEP_DBM) {
            walarc_set_folded_sleep(true, true);
            memset(st, 0, sizeof(*st));
            st->fold_sleeping = true;
            return;
        }
    }
#endif
#endif
}

static uint32_t current_timer_period = TOUCH_IDLE_POLL_MS;

static void status_timer_cb(lv_timer_t *timer) {
    struct walarc_ui_state next_state;
    collect_ui_state(&next_state);

    if (timer != NULL) {
        uint32_t target_period =
            next_state.touch_active ? TOUCH_ACTIVE_POLL_MS : TOUCH_IDLE_POLL_MS;
        if (target_period != current_timer_period) {
            current_timer_period = target_period;
            lv_timer_set_period(timer, target_period);
        }
    }

    bool need_render = false;
    bool partial_touch = false;
    uint8_t prev_cx = current_state.touch_cx;

    if (!state_initialized || next_state.touch_active != current_state.touch_active) {
        need_render = true;
    } else if (next_state.touch_active) {
        if (next_state.touch_cx != current_state.touch_cx ||
            next_state.touch_cy != current_state.touch_cy) {
            need_render = true;
            partial_touch = true;
        }
    } else if (memcmp(&next_state, &current_state, sizeof(next_state)) != 0) {
        need_render = true;
    }

    if (need_render) {
        current_state = next_state;
        state_initialized = true;
        render_portrait_screen(&current_state, partial_touch, prev_cx);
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

    /* Poll UI state at 20 ms when idle, boosting to 10 ms (100 Hz) while touching */
    lv_timer_create(status_timer_cb, TOUCH_IDLE_POLL_MS, NULL);

    return screen;
}
