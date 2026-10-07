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
#define UICR_APPROTECT_PALL_UNPROTECTED 0x50FA50FAUL

static int walarc_init_uicr(void)
{
    bool need_reset = false;
    uint32_t current_vreg = NRF_UICR_S->VREGHVOUT & UICR_VREGHVOUT_VREGHVOUT_Msk;
    uint32_t current_approtect = NRF_UICR_S->APPROTECT;
    uint32_t current_sec_approtect = NRF_UICR_S->SECUREAPPROTECT;

    if (current_vreg != UICR_VREGHVOUT_3V0 ||
        current_approtect != UICR_APPROTECT_PALL_UNPROTECTED ||
        current_sec_approtect != UICR_APPROTECT_PALL_UNPROTECTED) {

        /* Enable write to UICR / Flash controller */
        NRF_NVMC_S->CONFIG = NVMC_CONFIG_WEN_Wen << NVMC_CONFIG_WEN_Pos;
        while (NRF_NVMC_S->READY == NVMC_READY_READY_Busy) {
        }

        if (current_vreg != UICR_VREGHVOUT_3V0) {
            NRF_UICR_S->VREGHVOUT = UICR_VREGHVOUT_3V0;
            while (NRF_NVMC_S->READY == NVMC_READY_READY_Busy) {
            }
            need_reset = true;
        }

        if (current_approtect != UICR_APPROTECT_PALL_UNPROTECTED) {
            NRF_UICR_S->APPROTECT = UICR_APPROTECT_PALL_UNPROTECTED;
            while (NRF_NVMC_S->READY == NVMC_READY_READY_Busy) {
            }
            need_reset = true;
        }

        if (current_sec_approtect != UICR_APPROTECT_PALL_UNPROTECTED) {
            NRF_UICR_S->SECUREAPPROTECT = UICR_APPROTECT_PALL_UNPROTECTED;
            while (NRF_NVMC_S->READY == NVMC_READY_READY_Busy) {
            }
            need_reset = true;
        }

        NRF_NVMC_S->CONFIG = NVMC_CONFIG_WEN_Ren << NVMC_CONFIG_WEN_Pos;
        while (NRF_NVMC_S->READY == NVMC_READY_READY_Busy) {
        }

        if (need_reset) {
            /* Reset the SoC so the hardware reloads UICR */
            NVIC_SystemReset();
        }
    }

    return 0;
}

SYS_INIT(walarc_init_uicr, PRE_KERNEL_1, 0);
#endif
