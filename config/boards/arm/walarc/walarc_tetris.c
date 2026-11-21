/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 */

#include "walarc_tetris.h"

#include <string.h>
#include <zephyr/device.h>
#include <zephyr/kernel.h>

#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)

#define DT_DRV_COMPAT walarc_behavior_tetris

#include <drivers/behavior.h>
#include <zmk/behavior.h>
#include <zmk/keymap.h>

/* 7 SRS tetrominoes x 4 rotations packed as 4x4 bitmasks (MSB = row 0, col 0) */
static const uint16_t PIECES[7][4] = {
    {0x0F00, 0x2222, 0x00F0, 0x4444}, /* I */
    {0x6600, 0x6600, 0x6600, 0x6600}, /* O */
    {0x4E00, 0x4640, 0x0E40, 0x4C40}, /* T */
    {0x6C00, 0x4620, 0x06C0, 0x8C40}, /* S */
    {0xC600, 0x2640, 0x0C60, 0x4C80}, /* Z */
    {0x8E00, 0x6440, 0x0E20, 0x44C0}, /* J */
    {0x2E00, 0x4460, 0x0E80, 0xC440}, /* L */
};

static struct {
    uint16_t rows[20];
    uint32_t score;
    uint32_t rng;
    uint32_t seq;
    int64_t next_fall_ms;
    int64_t next_das_ms;
    int64_t next_soft_ms;
    uint16_t lines;
    uint8_t bag[7];
    uint8_t bag_idx;
    uint8_t piece;
    uint8_t rot;
    uint8_t next_piece;
    uint8_t level;
    int8_t px;
    int8_t py;
    int8_t held_dir;
    bool active;
    bool game_over;
    bool soft_held;
} g_tet;

static struct k_spinlock g_tet_lock;

uint16_t walarc_tetris_piece_mask(uint8_t piece, uint8_t rot) {
    return PIECES[piece % 7U][rot & 3U];
}

static uint32_t next_rand(void) {
    uint32_t x = g_tet.rng ? g_tet.rng : ((uint32_t)k_uptime_ticks() ^ 0xA5A55A5AU);
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    g_tet.rng = x ? x : 1U;
    return g_tet.rng;
}

static uint8_t pop_bag(void) {
    if (g_tet.bag_idx >= 7U) {
        for (uint8_t i = 0; i < 7U; i++) {
            g_tet.bag[i] = i;
        }
        for (uint8_t i = 6U; i > 0U; i--) {
            uint8_t j = (uint8_t)(next_rand() % (i + 1U));
            uint8_t tmp = g_tet.bag[i];
            g_tet.bag[i] = g_tet.bag[j];
            g_tet.bag[j] = tmp;
        }
        g_tet.bag_idx = 0U;
    }
    return g_tet.bag[g_tet.bag_idx++];
}

static int32_t fall_interval_ms(uint8_t level) {
    int32_t ms = 720 - ((int32_t)(level - 1U) * 45);
    return (ms < 90) ? 90 : ms;
}

static bool collides(uint8_t piece, uint8_t rot, int8_t px, int8_t py) {
    uint16_t m = PIECES[piece][rot];
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            if (m & (0x8000U >> (r * 4 + c))) {
                int bx = px + c;
                int by = py + r;
                if (bx < 0 || bx >= 10 || by >= 20) {
                    return true;
                }
                if (by >= 0 && (g_tet.rows[by] & (1U << bx))) {
                    return true;
                }
            }
        }
    }
    return false;
}

static void spawn_piece(int64_t now) {
    g_tet.piece = g_tet.next_piece;
    g_tet.next_piece = pop_bag();
    g_tet.rot = 0U;
    g_tet.px = 3;
    g_tet.py = (g_tet.piece == 0U) ? -1 : 0;
    g_tet.soft_held = false;
    g_tet.next_fall_ms = now + fall_interval_ms(g_tet.level);
    if (collides(g_tet.piece, g_tet.rot, g_tet.px, g_tet.py)) {
        g_tet.game_over = true;
    }
}

static void reset_locked(int64_t now) {
    uint32_t seq = g_tet.seq + 1U;
    uint32_t seed = g_tet.rng ^ (uint32_t)k_cycle_get_32() ^ ((uint32_t)now + 0x9E3779B9U);
    memset(&g_tet, 0, sizeof(g_tet));
    g_tet.rng = seed ? seed : 1U;
    g_tet.seq = seq;
    g_tet.bag_idx = 7U;
    g_tet.level = 1U;
    g_tet.active = true;
    g_tet.next_piece = pop_bag();
    spawn_piece(now);
}

static bool try_move(int8_t dx, int8_t dy) {
    if (!collides(g_tet.piece, g_tet.rot, (int8_t)(g_tet.px + dx), (int8_t)(g_tet.py + dy))) {
        g_tet.px = (int8_t)(g_tet.px + dx);
        g_tet.py = (int8_t)(g_tet.py + dy);
        g_tet.seq++;
        return true;
    }
    return false;
}

static void try_rotate(int8_t dir) {
    static const int8_t KICKS[6][2] = {{0, 0}, {-1, 0}, {1, 0}, {-2, 0}, {2, 0}, {0, -1}};
    uint8_t nrot = (uint8_t)((g_tet.rot + (dir > 0 ? 1U : 3U)) & 3U);
    for (size_t i = 0; i < ARRAY_SIZE(KICKS); i++) {
        int8_t nx = (int8_t)(g_tet.px + KICKS[i][0]);
        int8_t ny = (int8_t)(g_tet.py + KICKS[i][1]);
        if (!collides(g_tet.piece, nrot, nx, ny)) {
            g_tet.rot = nrot;
            g_tet.px = nx;
            g_tet.py = ny;
            g_tet.seq++;
            return;
        }
    }
}

static void lock_and_advance(int64_t now) {
    uint16_t m = PIECES[g_tet.piece][g_tet.rot];
    for (int r = 0; r < 4; r++) {
        for (int c = 0; c < 4; c++) {
            if (m & (0x8000U >> (r * 4 + c))) {
                int bx = g_tet.px + c;
                int by = g_tet.py + r;
                if (by < 0) {
                    g_tet.game_over = true;
                } else if (by < 20 && bx >= 0 && bx < 10) {
                    g_tet.rows[by] |= (uint16_t)(1U << bx);
                }
            }
        }
    }

    uint8_t cleared = 0U;
    int dst = 19;
    for (int src = 19; src >= 0; src--) {
        if (g_tet.rows[src] == 0x03FFU) {
            cleared++;
        } else {
            g_tet.rows[dst--] = g_tet.rows[src];
        }
    }
    while (dst >= 0) {
        g_tet.rows[dst--] = 0U;
    }

    if (cleared > 0U) {
        static const uint16_t PTS[5] = {0, 100, 300, 500, 800};
        g_tet.score += (uint32_t)PTS[cleared] * g_tet.level;
        g_tet.lines += cleared;
        uint8_t lv = (uint8_t)(1U + g_tet.lines / 10U);
        g_tet.level = (lv > 15U) ? 15U : lv;
    }

    if (!g_tet.game_over) {
        spawn_piece(now);
    }
    g_tet.seq++;
}

static void step_down(int64_t now, bool soft) {
    if (try_move(0, 1)) {
        if (soft) {
            g_tet.score++;
        }
        g_tet.next_fall_ms = now + fall_interval_ms(g_tet.level);
    } else if (!soft) {
        lock_and_advance(now);
    }
}

void walarc_tetris_tick_and_view(struct walarc_tetris_view *out) {
    bool layer_on = zmk_keymap_layer_active(WALARC_TETRIS_LAYER);
    int64_t now = k_uptime_get();

    K_SPINLOCK(&g_tet_lock) {
        if (!layer_on) {
            g_tet.active = false;
            g_tet.held_dir = 0;
            g_tet.soft_held = false;
            memset(out, 0, sizeof(*out));
        } else {
            if (!g_tet.active) {
                reset_locked(now);
            }
            if (!g_tet.game_over) {
                if (g_tet.held_dir != 0 && now >= g_tet.next_das_ms) {
                    g_tet.next_das_ms = now + 50;
                    try_move(g_tet.held_dir, 0);
                }
                if (g_tet.soft_held && now >= g_tet.next_soft_ms) {
                    g_tet.next_soft_ms = now + 55;
                    step_down(now, true);
                }
                if (now >= g_tet.next_fall_ms) {
                    g_tet.next_fall_ms = now + fall_interval_ms(g_tet.level);
                    step_down(now, false);
                }
            }

            int8_t gy = g_tet.py;
            if (!g_tet.game_over) {
                while (!collides(g_tet.piece, g_tet.rot, g_tet.px, (int8_t)(gy + 1))) {
                    gy++;
                }
            }

            out->active = true;
            out->game_over = g_tet.game_over;
            out->piece = g_tet.piece;
            out->rot = g_tet.rot;
            out->px = g_tet.px;
            out->py = g_tet.py;
            out->ghost_y = gy;
            out->next_piece = g_tet.next_piece;
            out->level = g_tet.level;
            memcpy(out->rows, g_tet.rows, sizeof(out->rows));
            out->score = g_tet.score;
            out->seq = g_tet.seq;
        }
    }
}

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

static int tetris_binding_pressed(struct zmk_behavior_binding *binding,
                                  struct zmk_behavior_binding_event event) {
    ARG_UNUSED(event);
    uint32_t cmd = binding->param1;
    int64_t now = k_uptime_get();

    if (cmd == WALARC_TET_START) {
        K_SPINLOCK(&g_tet_lock) {
            reset_locked(now);
        }
        zmk_keymap_layer_activate(WALARC_TETRIS_LAYER, false);
        return ZMK_BEHAVIOR_OPAQUE;
    }

    if (cmd == WALARC_TET_EXIT) {
        K_SPINLOCK(&g_tet_lock) {
            g_tet.active = false;
            g_tet.held_dir = 0;
            g_tet.soft_held = false;
        }
        zmk_keymap_layer_to(0, false);
        return ZMK_BEHAVIOR_OPAQUE;
    }

    K_SPINLOCK(&g_tet_lock) {
        if (!g_tet.active) {
            reset_locked(now);
        }
        if (g_tet.game_over) {
            if (cmd == WALARC_TET_DROP) {
                reset_locked(now);
            }
        } else {
            switch (cmd) {
            case WALARC_TET_LEFT:
                g_tet.held_dir = -1;
                g_tet.next_das_ms = now + 160;
                try_move(-1, 0);
                break;
            case WALARC_TET_RIGHT:
                g_tet.held_dir = 1;
                g_tet.next_das_ms = now + 160;
                try_move(1, 0);
                break;
            case WALARC_TET_DOWN:
                g_tet.soft_held = true;
                g_tet.next_soft_ms = now + 55;
                step_down(now, true);
                break;
            case WALARC_TET_RCW:
                try_rotate(1);
                break;
            case WALARC_TET_RCCW:
                try_rotate(-1);
                break;
            case WALARC_TET_DROP: {
                uint8_t dropped = 0U;
                while (!collides(g_tet.piece, g_tet.rot, g_tet.px, (int8_t)(g_tet.py + 1))) {
                    g_tet.py++;
                    dropped++;
                }
                g_tet.score += (uint32_t)dropped * 2U;
                lock_and_advance(now);
                break;
            }
            default:
                break;
            }
        }
    }

    return ZMK_BEHAVIOR_OPAQUE;
}

static int tetris_binding_released(struct zmk_behavior_binding *binding,
                                   struct zmk_behavior_binding_event event) {
    ARG_UNUSED(event);
    uint32_t cmd = binding->param1;

    K_SPINLOCK(&g_tet_lock) {
        if (cmd == WALARC_TET_LEFT && g_tet.held_dir < 0) {
            g_tet.held_dir = 0;
        } else if (cmd == WALARC_TET_RIGHT && g_tet.held_dir > 0) {
            g_tet.held_dir = 0;
        } else if (cmd == WALARC_TET_DOWN) {
            g_tet.soft_held = false;
        }
    }

    return ZMK_BEHAVIOR_OPAQUE;
}

static const struct behavior_driver_api tetris_driver_api = {
    .binding_pressed = tetris_binding_pressed,
    .binding_released = tetris_binding_released,
};

#define TETRIS_INST(n)                                                                             \
    BEHAVIOR_DT_INST_DEFINE(n, NULL, NULL, NULL, NULL, POST_KERNEL,                                \
                            CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, &tetris_driver_api);

DT_INST_FOREACH_STATUS_OKAY(TETRIS_INST)

#endif /* DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) */
#endif /* !CONFIG_ZMK_SPLIT || CONFIG_ZMK_SPLIT_ROLE_CENTRAL */
