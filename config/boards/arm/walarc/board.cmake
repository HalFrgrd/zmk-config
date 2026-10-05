# Copyright (c) 2026 The ZMK Contributors
# SPDX-License-Identifier: MIT

board_runner_args(nrfjprog "--nrf-family=NRF53" "--coprocessor=CP_APPLICATION" "--softreset")
include(${ZEPHYR_BASE}/boards/common/nrfjprog.board.cmake)
