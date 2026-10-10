/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/kernel.h>
#include <lvgl.h>

lv_obj_t *zmk_display_status_screen(void);

#define BOX_SIZE 58
#define SCREEN_W 176
#define SCREEN_H 176

static lv_obj_t *square;
static lv_obj_t *label;

static int16_t pos_x = 10;
static int16_t pos_y = 20;
static int16_t vel_x = 3;
static int16_t vel_y = 2;

static uint8_t color_idx = 0;

struct color_entry {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    const char *name;
    bool light;
};

static const struct color_entry palette[] = {
    { 255, 0,   0,   "RED",     false },
    { 0,   255, 0,   "GREEN",   true  },
    { 0,   0,   255, "BLUE",    false },
    { 255, 255, 0,   "YELLOW",  true  },
    { 0,   255, 255, "CYAN",    true  },
    { 255, 0,   255, "MAGENTA", false },
    { 255, 255, 255, "WHITE",   true  },
};

#define PALETTE_SIZE (sizeof(palette) / sizeof(palette[0]))

static void anim_timer_cb(lv_timer_t *timer) {
    ARG_UNUSED(timer);
    bool bounced = false;

    pos_x += vel_x;
    pos_y += vel_y;

    if (pos_x <= 0) {
        pos_x = 0;
        vel_x = -vel_x;
        bounced = true;
    } else if (pos_x + BOX_SIZE >= SCREEN_W) {
        pos_x = SCREEN_W - BOX_SIZE;
        vel_x = -vel_x;
        bounced = true;
    }

    if (pos_y <= 0) {
        pos_y = 0;
        vel_y = -vel_y;
        bounced = true;
    } else if (pos_y + BOX_SIZE >= SCREEN_H) {
        pos_y = SCREEN_H - BOX_SIZE;
        vel_y = -vel_y;
        bounced = true;
    }

    if (bounced) {
        color_idx = (color_idx + 1) % PALETTE_SIZE;
        const struct color_entry *c = &palette[color_idx];
        lv_color_t col = lv_color_make(c->r, c->g, c->b);

        lv_obj_set_style_bg_color(square, col, LV_PART_MAIN);
        lv_label_set_text(label, c->name);

        if (c->light) {
            lv_obj_set_style_text_color(label, lv_color_black(), LV_PART_MAIN);
        } else {
            lv_obj_set_style_text_color(label, lv_color_white(), LV_PART_MAIN);
        }
    }

    lv_obj_set_pos(square, pos_x, pos_y);
}

lv_obj_t *zmk_display_status_screen(void) {
    lv_obj_t *screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(screen, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, LV_PART_MAIN);

    /* Background title: WALARC COLOR */
    lv_obj_t *title = lv_label_create(screen);
    lv_label_set_text(title, "WALARC COLOR");
    lv_obj_set_style_text_color(title, lv_color_make(0, 255, 255), LV_PART_MAIN);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 4);

    /* Bottom color test strip */
    for (int i = 0; i < PALETTE_SIZE; i++) {
        lv_obj_t *bar = lv_obj_create(screen);
        lv_obj_set_size(bar, SCREEN_W / PALETTE_SIZE, 4);
        lv_obj_set_pos(bar, i * (SCREEN_W / PALETTE_SIZE), SCREEN_H - 4);
        lv_obj_set_style_bg_color(bar, lv_color_make(palette[i].r, palette[i].g, palette[i].b), LV_PART_MAIN);
        lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, 0, LV_PART_MAIN);
        lv_obj_set_style_border_width(bar, 0, LV_PART_MAIN);
        lv_obj_clear_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    }

    /* Bouncing Square */
    square = lv_obj_create(screen);
    lv_obj_set_size(square, BOX_SIZE, BOX_SIZE);
    lv_obj_set_pos(square, pos_x, pos_y);

    const struct color_entry *c = &palette[color_idx];
    lv_obj_set_style_bg_color(square, lv_color_make(c->r, c->g, c->b), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(square, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(square, 6, LV_PART_MAIN);
    lv_obj_set_style_border_width(square, 0, LV_PART_MAIN);
    lv_obj_clear_flag(square, LV_OBJ_FLAG_SCROLLABLE);

    label = lv_label_create(square);
    lv_label_set_text(label, c->name);
    lv_obj_set_style_text_color(label, c->light ? lv_color_black() : lv_color_white(), LV_PART_MAIN);
    lv_obj_center(label);

    /* Animation timer: 40 ms interval (~25 FPS) */
    lv_timer_create(anim_timer_cb, 40, NULL);

    return screen;
}
