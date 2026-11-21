# Copyright (c) 2026 The ZMK Contributors
# SPDX-License-Identifier: MIT

zephyr_library()
zephyr_library_include_directories(${CMAKE_SOURCE_DIR}/include)
zephyr_library_sources(walarc_init.c)
zephyr_library_sources(display_lpm013m126a.c)
zephyr_library_sources(walarc_tetris.c)
zephyr_library_sources_ifdef(CONFIG_INPUT input_mtch6102.c)

if(CONFIG_ZMK_DISPLAY AND CONFIG_ZMK_DISPLAY_STATUS_SCREEN_CUSTOM)
  zephyr_library_sources(walarc_display.c)
endif()
