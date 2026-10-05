# Personal ZMK Firmware Configuration

This repository contains custom ZMK firmware configurations for:
- **Walarc**: Ergonomic split low-profile keyboard (Holyiot 20046 / nRF5340, direct-switch to pin, HV mode 3.0V).
- **HAL9000**: Split keyboard with nice!nano v2 and wireless dongle.

---

## 1. Walarc Keyboard (nRF5340)

### Hardware Specifications
- **Microcontroller:** Holyiot 20046 (Nordic **nRF5340** Dual-Core: Cortex-M33 Application Core + Cortex-M33 Network Core)
- **Power Architecture:** High Voltage (HV) Mode via `VDDH` (`VSYS` ~3.7V–5.0V from LiPo / USB)
- **GPIO Voltage:** Configured to **3.0V** (UICR `VREGHVOUT` programmed to `0x4`), matching the 3.3V peripheral domain powered by `RT9080-33GJ5` LDO.
- **Key Matrix:** Direct GPIO to Ground (`zmk,kscan-gpio-direct`), no row/col matrix diodes.
  - Left Half: 22 switches (SW1–SW20, SW24, SW25)
  - Right Half: 22 switches (SW1–SW20, SW24, SW25)
  - Total: 44 keys
- **Peripherals & Expansion:**
  - I2C Bus (`i2c1`) connected to Module 1 (MTCH6102 capacitive trackpad)
  - SPI Bus connected to Module 1 & Module 2 (LCD / Sensors)
  - Power gate: `VPERIPH_EN` controls peripheral rail via `zmk,ext-power-generic`
  - Battery sense: 2:1 voltage divider (1MΩ / 1MΩ) on ADC channel 7 (`AIN7` / `P0.28`)

### Building Walarc with Nix on NixOS
```bash
nix build .#walarc        # Builds both left and right
nix build .#walarc_left   # Builds left half
nix build .#walarc_right  # Builds right half
```

---

## 2. HAL9000 Keyboard (nice!nano v2 + Dongle)

- Builds in GitHub Actions or locally in Nix / Docker.
- Supports `hal9000_left`, `hal9000_right`, and `hal9000_dongle`.
- Uses a nice!nano v2 as a dedicated wireless USB dongle to avoid BIOS/startup Bluetooth issues.

### Building HAL9000 with Nix
```bash
nix build .#hal9000_dongle
nix build .#hal9000_left
nix build .#hal9000_right
```

---

## Flashing the Holyiot 20046 (nRF5340)

The Holyiot 20046 breaks out SWD via `SWDIO` (Pad 3), `SWCLK` (Pad 2), `RESET` (Pad 4), and `GND` (Pads 44/45).

```bash
# Application Core (ZMK):
nrfjprog --program result/walarc_left.hex --sectorerase --reset --family NRF53 --coprocessor CP_APPLICATION

# Network Core (BLE Controller):
nrfjprog --program result/cpunet.hex --sectorerase --reset --family NRF53 --coprocessor CP_NETWORK
```
