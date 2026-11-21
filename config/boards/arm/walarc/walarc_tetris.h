/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#define WALARC_TETRIS_LAYER 5

enum walarc_tetris_cmd {
    WALARC_TET_START = 0,
    WALARC_TET_EXIT  = 1,
    WALARC_TET_LEFT  = 2,
    WALARC_TET_RIGHT = 3,
    WALARC_TET_DOWN  = 4,
    WALARC_TET_RCW   = 5,
    WALARC_TET_RCCW  = 6,
    WALARC_TET_DROP  = 7,
};

struct walarc_tetris_view {
    bool active;
    bool game_over;
    uint8_t piece;
    uint8_t rot;
    int8_t px;
    int8_t py;
    int8_t ghost_y;
    uint8_t next_piece;
    uint8_t level;
    uint16_t rows[20];
    uint32_t score;
    uint32_t seq;
};

uint16_t walarc_tetris_piece_mask(uint8_t piece, uint8_t rot);
void walarc_tetris_tick_and_view(struct walarc_tetris_view *out);
