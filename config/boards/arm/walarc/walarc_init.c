/*
 * Copyright (c) 2026 The ZMK Contributors
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <soc.h>

#if defined(CONFIG_SOC_NRF5340_CPUAPP)
/*
 * On nRF5340 in High Voltage mode (VDDH connected to VSYS),
 * the internal regulator output VDD voltage is configured by UICR.VREGHVOUT.
 * 0x0 = 1.8V (default)
 * 0x1 = 2.1V
 * 0x2 = 2.4V
 * 0x3 = 2.7V
 * 0x4 = 3.0V
 * 0x5 = 3.3V
 */
#define UICR_VREGHVOUT_3V0 0x4UL

static int walarc_init_reghv(void)
{
    uint32_t current_val = NRF_UICR_S->VREGHVOUT & UICR_VREGHVOUT_VREGHVOUT_Msk;

    if (current_val != UICR_VREGHVOUT_3V0) {
        /* Enable write to UICR / Flash controller */
        NRF_NVMC_S->CONFIG = NVMC_CONFIG_WEN_Wen << NVMC_CONFIG_WEN_Pos;
        while (NRF_NVMC_S->READY == NVMC_READY_READY_Busy) {
        }

        NRF_UICR_S->VREGHVOUT = UICR_VREGHVOUT_3V0;
        while (NRF_NVMC_S->READY == NVMC_READY_READY_Busy) {
        }

        NRF_NVMC_S->CONFIG = NVMC_CONFIG_WEN_Ren << NVMC_CONFIG_WEN_Pos;
        while (NRF_NVMC_S->READY == NVMC_READY_READY_Busy) {
        }

        /* Reset the SoC so the hardware reloads UICR and sets VREGH to 3.0V */
        NVIC_SystemReset();
    }

    return 0;
}

SYS_INIT(walarc_init_reghv, PRE_KERNEL_1, 0);
#endif
