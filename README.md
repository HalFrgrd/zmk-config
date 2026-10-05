# Walarc ZMK Firmware Configuration

Custom ZMK firmware configuration for the **Walarc** ergonomic split low-profile keyboard.

## Hardware Specifications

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

---

## Directory Layout

```
firmware/
├── flake.nix                       # Pure NixOS build flake powered by zmk-nix
├── .gitignore
├── config/
│   ├── west.yml                    # West manifest pointing to HalFrgrd/zmk fork
│   ├── walarc.keymap               # 44-key ergo keymap (QWERTY, Lower, Raise, Adjust)
│   ├── walarc_left.conf            # Left side configuration
│   ├── walarc_right.conf           # Right side configuration
│   └── boards/arm/walarc/          # Custom nRF5340 board definition
│       ├── board.yml               # Zephyr Hardware Model v2 board declaration
│       ├── board.cmake             # Flashing runner config
│       ├── CMakeLists.txt          # Board support CMake logic
│       ├── Kconfig.board           # Board symbols
│       ├── Kconfig.defconfig       # Default board options
│       ├── walarc_init.c           # Early SYS_INIT to configure UICR VREGHVOUT = 3.0V
│       ├── walarc.dtsi             # Shared DTS (transform, battery ADC, regulators)
│       ├── walarc_left.dts         # Left direct GPIO pinout & central role
│       ├── walarc_left_defconfig
│       ├── walarc_right.dts        # Right direct GPIO pinout & peripheral role
│       ├── walarc_right_defconfig
│       └── walarc.zmk.yml          # ZMK metadata
```

---

## Building with Nix on NixOS

This repository uses [zmk-nix](https://github.com/lilyinstarlight/zmk-nix) for reproducible builds on NixOS without needing manual Zephyr SDK installations.

### 1. Update West Dependencies & Lock Hash
When setting up for the first time or after updating `config/west.yml`:
```bash
nix run .#update
```
This fetches the dependencies from your `HalFrgrd/zmk` fork and calculates the `zephyrDepsHash` in `flake.nix`.

### 2. Build Firmware
To build both left and right sides:
```bash
nix build
```

To build an individual half:
```bash
nix build .#walarc_left
nix build .#walarc_right
```

Compiled firmware artifacts will be placed in `./result/`.

### 3. Enter Development Shell
If you want to run `west` commands interactively:
```bash
nix develop
```

---

## Flashing the Holyiot 20046 (nRF5340)

The Holyiot 20046 breaks out SWD via `SWDIO` (Pad 3), `SWCLK` (Pad 2), `RESET` (Pad 4), and `GND` (Pads 44/45).

### Flashing via nrfjprog (J-Link / Nordic nRF DK / Debug Probe):

1. **Application Core (ZMK):**
   ```bash
   nrfjprog --program result/walarc_left.hex --sectorerase --reset --family NRF53 --coprocessor CP_APPLICATION
   ```

2. **Network Core (BLE Controller):**
   When flashing a fresh nRF5340 chip, flash the network core controller image:
   ```bash
   nrfjprog --program result/cpunet.hex --sectorerase --reset --family NRF53 --coprocessor CP_NETWORK
   ```

---

## Pushing to your Remote `zmk-config`

To push this repository to GitHub:
```bash
cd firmware
git add .
git commit -m "feat: initial walarc zmk-config for holyiot 20046"
git push -u origin main
```
