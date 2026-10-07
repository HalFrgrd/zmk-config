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

### ⚠️ Critical Finding: `probe-rs` Dual-Core Bug & Fix (PR #4233)
The nRF5340 is a dual-core SoC (Application Core + Network Core). On older versions of `probe-rs` (<= v0.32.0), cross-core flashing suffered from two critical bugs ([Issue #3053](https://github.com/probe-rs/probe-rs/issues/3053)):
1. **Cross-core wipe / lock:** Erasing or unlocking one core triggered a security mass-erase that wiped the other core.
2. **`Erasing 2` timeout:** Flashing a combined image containing both cores timed out because `probe-rs` checked AP1 (Network Core) before releasing `RESET.NETWORK.FORCEOFF`.

**This was fixed in [PR #4233](https://github.com/probe-rs/probe-rs/pull/4233)** (*"fix(nrf53): restore network access across app resets"*, merged Aug 9, 2026).

#### Required `probe-rs` Installation
Install `probe-rs` built from `master` (post-v0.32.0):
```bash
cargo install --git https://github.com/probe-rs/probe-rs --locked probe-rs-tools
```

---

### SWD Pinout (Header J4)
The Holyiot 20046 module SWD signals are routed to the 4-pin 1.27mm header **J4**:
* **Pin 1:** `SWCLK`
* **Pin 2:** `SWDIO`
* **Pin 3:** `VSWD` (Target VDD sense)
* **Pin 4:** `GND`

*Note: Ensure the board is powered (USB-C connected or battery switch ON) when flashing.*

---

### Initial SWD Flashing (One-Shot Unified Flashing)

Using the updated `probe-rs`, you can flash MCUboot, ZMK, and the BLE Network Core in a single pass:

```bash
# Left Half:
sudo probe-rs download --chip nRF5340_xxAA --speed 500 --binary-format hex --verify walarc_left_full.hex --allow-erase-all

# Right Half:
sudo probe-rs download --chip nRF5340_xxAA --speed 500 --binary-format hex --verify walarc_right_full.hex --allow-erase-all
```

#### Memory Layout in `walarc_*_full.hex`:
* `0x00000000 - 0x0000C2DC`: MCUboot Bootloader (Application Core)
* `0x00010000 - 0x00034110`: ZMK Keyboard Firmware (Application Core `slot0`)
* `0x01000000 - 0x0101F64C`: Zephyr HCI IPC BLE Controller (Network Core)

#### Alternative: Application-Only Flashing (`APPONLY`)
If the Network Core is already flashed and you only want to reflash the Application Core without touching or wiping the Network Core, use the dedicated target introduced in PR #4233:
```bash
sudo probe-rs download --chip nRF5340_xxAA_APPONLY --speed 500 --binary-format hex --verify walarc_left_mcuboot_combined.hex --allow-erase-all
```

---

### USB Firmware Upgrades via MCUboot (No SWD Needed!)

Once MCUboot is installed, future ZMK updates can be flashed over USB without any programmer wires:

1. **Enter Bootloader Mode:**
   * **Press Reset (`SW21`)**: Pressing the physical reset button pulls `nRESET` low (`RESETREAS.RESETPIN`), signaling MCUboot via `CONFIG_BOOT_SERIAL_PIN_RESET=y` to enter DFU mode immediately.
   * **Software Keycode**: Press the `&bootloader` keycode on the `ADJUST` layer (writes boot mode flag to `&gpregret1` retention register and reboots).
   * **Emergency Fallback**: Plug in USB while holding the **Space key (`SW25`)** on `P0.14`.
   * *Note: Normal USB plug-in or battery switch-on (`RESETREAS.POR`) skips DFU and boots ZMK instantly in < 5ms.*
   * Verify `Walarc Bootloader` enumerates on `/dev/ttyACM0`.

2. **Upload New Firmware:**
   ```bash
   uvx smpmgr --port /dev/ttyACM0 upgrade result/walarc_left.signed.bin
   ```
   *(Or `walarc_right.signed.bin` for the right half).*
