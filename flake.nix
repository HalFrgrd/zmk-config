{
  description = "Personal ZMK Firmware Configuration (Walarc & HAL9000)";

  inputs = {
    nixpkgs.url = "github:NixOS/nixpkgs/nixpkgs-unstable";

    zmk-nix = {
      url = "github:lilyinstarlight/zmk-nix";
      inputs.nixpkgs.follows = "nixpkgs";
    };
  };

  outputs = { self, nixpkgs, zmk-nix }: let
    forAllSystems = nixpkgs.lib.genAttrs (nixpkgs.lib.attrNames zmk-nix.packages);
    configSrc = nixpkgs.lib.sourceFilesBySuffices self [
      ".board" ".c" ".h" ".cmake" ".conf" ".defconfig" ".dts" ".dtsi"
      ".json" ".keymap" ".overlay" ".shield" ".yml" ".yaml" "_defconfig"
      "Kconfig" "CMakeLists.txt"
    ];
  in {
    packages = forAllSystems (system: rec {
      default = walarc;
      firmware = walarc;

      imgtoolPython = nixpkgs.legacyPackages.${system}.python3.withPackages (ps: [
        ps.click
        ps.cryptography
        ps.intelhex
        ps.cbor2
      ]);

      # Walarc (Holyiot 20046 / nRF5340)
      walarc = (zmk-nix.legacyPackages.${system}.buildSplitKeyboard {
        name = "walarc-firmware";
        src = configSrc;
        board = "walarc_%PART%/nrf5340/cpuapp";
        zephyrDepsHash = "sha256-kWUghcKdvd9Sd/kPtwBXJh7x3aA0Obg04CaOmzR01ms=";
        extraCmakeFlags = [ "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" ];
        nativeBuildInputs = [ imgtoolPython ];
        preConfigure = ''
          westBuildFlagsArray+=("-DIMGTOOL=$westDeps/bootloader/mcuboot/scripts/imgtool.py")
        '';
        installPhase = ''
          runHook preInstall
          mkdir -p $out
          if [ -f zephyr/zmk.signed.bin ]; then
            cp zephyr/zmk.signed.bin $out/zmk.signed.bin
            cp zephyr/zmk.signed.bin $out/zmk.bin
          else
            cp zephyr/zmk.bin $out/zmk.bin
          fi
          if [ -f zephyr/zmk.signed.hex ]; then
            cp zephyr/zmk.signed.hex $out/zmk.signed.hex
            cp zephyr/zmk.signed.hex $out/zmk.hex
          else
            cp zephyr/zmk.hex $out/zmk.hex
          fi
          cp zephyr/zmk.elf $out/zmk.elf
          touch $out/zmk.uf2
          runHook postInstall
        '';

        meta = {
          description = "Walarc Low Profile Split Keyboard Firmware (ZMK / nRF5340)";
          license = nixpkgs.lib.licenses.mit;
          platforms = nixpkgs.lib.platforms.all;
        };
      }).overrideAttrs (old: {
        buildCommand = ''
          mkdir -p $out
          ln -s ${old.left}/zmk.hex $out/walarc_left.hex
          ln -s ${old.right}/zmk.hex $out/walarc_right.hex
          ln -s ${old.left}/zmk.bin $out/walarc_left.bin
          ln -s ${old.right}/zmk.bin $out/walarc_right.bin
          ln -s ${old.left}/zmk.elf $out/walarc_left.elf
          ln -s ${old.right}/zmk.elf $out/walarc_right.elf
          if [ -f ${old.left}/zmk.signed.bin ]; then
            ln -s ${old.left}/zmk.signed.bin $out/walarc_left.signed.bin
            ln -s ${old.right}/zmk.signed.bin $out/walarc_right.signed.bin
          fi
          if [ -f ${old.left}/zmk.signed.hex ]; then
            ln -s ${old.left}/zmk.signed.hex $out/walarc_left.signed.hex
            ln -s ${old.right}/zmk.signed.hex $out/walarc_right.signed.hex
          fi
        '';
      });

      walarc_left = zmk-nix.legacyPackages.${system}.buildKeyboard {
        name = "walarc-left";
        src = configSrc;
        board = "walarc_left/nrf5340/cpuapp";
        zephyrDepsHash = "sha256-kWUghcKdvd9Sd/kPtwBXJh7x3aA0Obg04CaOmzR01ms=";
        extraCmakeFlags = [ "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" ];
        nativeBuildInputs = [ imgtoolPython ];
        preConfigure = ''
          westBuildFlagsArray+=("-DIMGTOOL=$westDeps/bootloader/mcuboot/scripts/imgtool.py")
        '';
        installPhase = ''
          runHook preInstall
          mkdir -p $out
          if [ -f zephyr/zmk.signed.bin ]; then
            cp zephyr/zmk.signed.bin $out/walarc_left.signed.bin
            cp zephyr/zmk.signed.bin $out/walarc_left.bin
          else
            cp zephyr/zmk.bin $out/walarc_left.bin
          fi
          if [ -f zephyr/zmk.signed.hex ]; then
            cp zephyr/zmk.signed.hex $out/walarc_left.signed.hex
            cp zephyr/zmk.signed.hex $out/walarc_left.hex
          else
            cp zephyr/zmk.hex $out/walarc_left.hex
          fi
          cp zephyr/zmk.elf $out/walarc_left.elf
          runHook postInstall
        '';
      };

      walarc_right = zmk-nix.legacyPackages.${system}.buildKeyboard {
        name = "walarc-right";
        src = configSrc;
        board = "walarc_right/nrf5340/cpuapp";
        zephyrDepsHash = "sha256-kWUghcKdvd9Sd/kPtwBXJh7x3aA0Obg04CaOmzR01ms=";
        extraCmakeFlags = [ "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" ];
        nativeBuildInputs = [ imgtoolPython ];
        preConfigure = ''
          westBuildFlagsArray+=("-DIMGTOOL=$westDeps/bootloader/mcuboot/scripts/imgtool.py")
        '';
        installPhase = ''
          runHook preInstall
          mkdir -p $out
          if [ -f zephyr/zmk.signed.bin ]; then
            cp zephyr/zmk.signed.bin $out/walarc_right.signed.bin
            cp zephyr/zmk.signed.bin $out/walarc_right.bin
          else
            cp zephyr/zmk.bin $out/walarc_right.bin
          fi
          if [ -f zephyr/zmk.signed.hex ]; then
            cp zephyr/zmk.signed.hex $out/walarc_right.signed.hex
            cp zephyr/zmk.signed.hex $out/walarc_right.hex
          else
            cp zephyr/zmk.hex $out/walarc_right.hex
          fi
          cp zephyr/zmk.elf $out/walarc_right.elf
          runHook postInstall
        '';
      };

      walarc_reset = zmk-nix.legacyPackages.${system}.buildKeyboard {
        name = "walarc-settings-reset";
        src = configSrc;
        board = "walarc_left/nrf5340/cpuapp";
        shield = "settings_reset";
        zephyrDepsHash = "sha256-kWUghcKdvd9Sd/kPtwBXJh7x3aA0Obg04CaOmzR01ms=";
        extraCmakeFlags = [ "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" ];
        nativeBuildInputs = [ imgtoolPython ];
        preConfigure = ''
          westBuildFlagsArray+=("-DIMGTOOL=$westDeps/bootloader/mcuboot/scripts/imgtool.py")
        '';
        installPhase = ''
          runHook preInstall
          mkdir -p $out
          if [ -f zephyr/zmk.signed.bin ]; then
            cp zephyr/zmk.signed.bin $out/settings_reset.signed.bin
            cp zephyr/zmk.signed.bin $out/settings_reset.bin
          else
            cp zephyr/zmk.bin $out/settings_reset.bin
          fi
          if [ -f zephyr/zmk.signed.hex ]; then
            cp zephyr/zmk.signed.hex $out/settings_reset.signed.hex
            cp zephyr/zmk.signed.hex $out/settings_reset.hex
          else
            cp zephyr/zmk.hex $out/settings_reset.hex
          fi
          cp zephyr/zmk.elf $out/settings_reset.elf
          runHook postInstall
        '';
      };

      # HAL9000 (nice!nano v2)
      hal9000 = zmk-nix.legacyPackages.${system}.buildSplitKeyboard {
        name = "hal9000-firmware";
        src = configSrc;
        board = "nice_nano/nrf52840/zmk";
        shield = "hal9000_%PART%";
        zephyrDepsHash = "sha256-kWUghcKdvd9Sd/kPtwBXJh7x3aA0Obg04CaOmzR01ms=";
        westDeps = walarc.left.westDeps;
        extraCmakeFlags = [ "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" ];
      };

      hal9000_dongle = zmk-nix.legacyPackages.${system}.buildKeyboard {
        name = "hal9000-dongle";
        src = configSrc;
        board = "nice_nano/nrf52840/zmk";
        shield = "hal9000_dongle";
        zephyrDepsHash = "sha256-kWUghcKdvd9Sd/kPtwBXJh7x3aA0Obg04CaOmzR01ms=";
        westDeps = walarc.left.westDeps;
        extraCmakeFlags = [ "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" ];
      };

      # Network Core BLE Controller (hci_ipc for nRF5340)
      cpunet = let
        cpunetConf = nixpkgs.legacyPackages.${system}.writeText "cpunet.conf" ''
          CONFIG_CLOCK_CONTROL_NRF_K32SRC_RC=y
          CONFIG_CLOCK_CONTROL_NRF_K32SRC_XTAL=n
          CONFIG_CLOCK_CONTROL_NRF_K32SRC_RC_CALIBRATION=y
          CONFIG_CLOCK_CONTROL_NRF_K32SRC_500PPM=y
          CONFIG_NRF_APPROTECT_LOCK=n
          CONFIG_NRF_APPROTECT_USE_UICR=y
          CONFIG_NRF_APPROTECT_USER_HANDLING=n
        '';
      in zmk-nix.legacyPackages.${system}.buildZephyrPackage {
        name = "hci-ipc";
        src = configSrc;
        westRoot = "config";
        zephyrDepsHash = "sha256-kWUghcKdvd9Sd/kPtwBXJh7x3aA0Obg04CaOmzR01ms=";
        westBuildFlags = [
          "-b" "nrf5340dk/nrf5340/cpunet"
          "zephyr/samples/bluetooth/hci_ipc"
          "--"
          "-DCMAKE_POLICY_VERSION_MINIMUM=3.5"
          "-DOVERLAY_CONFIG=${cpunetConf}"
        ];
        installPhase = ''
          runHook preInstall
          mkdir -p $out
          cp zephyr/zephyr.hex $out/hci_ipc.hex
          cp zephyr/zephyr.hex $out/hci_rpmsg.hex
          runHook postInstall
        '';
      };

      # MCUboot Bootloader (with USB CDC-ACM Serial Recovery)
      mcuboot = let
        mcubootConf = nixpkgs.legacyPackages.${system}.writeText "mcuboot.conf" ''
          CONFIG_MULTITHREADING=y
          CONFIG_NORDIC_QSPI_NOR=n
          CONFIG_SPI=n

          CONFIG_BOOT_SIGNATURE_TYPE_NONE=y
          CONFIG_BOOT_VALIDATE_SLOT0=n

          CONFIG_MCUBOOT_SERIAL=y
          CONFIG_BOOT_SERIAL_UART=n
          CONFIG_BOOT_SERIAL_CDC_ACM=y
          CONFIG_UART_CONSOLE=n

          CONFIG_MCUBOOT_SERIAL_DIRECT_IMAGE_UPLOAD=y
          CONFIG_BOOT_ERASE_PROGRESSIVELY=y

          CONFIG_USB_DEVICE_STACK=y
          CONFIG_USB_DEVICE_PRODUCT="Walarc Bootloader"
          CONFIG_USB_DEVICE_MANUFACTURER="Walarc"
          CONFIG_USB_DEVICE_VID=0x1d50
          CONFIG_USB_DEVICE_PID=0x615e

          CONFIG_BOOT_SERIAL_WAIT_FOR_DFU=n
          CONFIG_BOOT_SERIAL_PIN_RESET=y
          CONFIG_RETAINED_MEM=y
          CONFIG_RETENTION=y
          CONFIG_RETENTION_BOOT_MODE=y
          CONFIG_BOOT_SERIAL_BOOT_MODE=y
          CONFIG_BOOT_SERIAL_ENTRANCE_GPIO=y

          CONFIG_NRF_APPROTECT_LOCK=n
          CONFIG_NRF_SECURE_APPROTECT_LOCK=n
          CONFIG_NRF_APPROTECT_USE_UICR=y
          CONFIG_NRF_SECURE_APPROTECT_USE_UICR=y
          CONFIG_NRF_APPROTECT_USER_HANDLING=n
        '';
        mcubootOverlay = nixpkgs.legacyPackages.${system}.writeText "mcuboot.overlay" ''
          / {
              chosen {
                  zephyr,code-partition = &boot_partition;
              };

              aliases {
                  mcuboot-button0 = &boot_button;
              };

              buttons {
                  compatible = "gpio-keys";
                  boot_button: boot_button {
                      gpios = <&gpio0 14 (GPIO_ACTIVE_LOW | GPIO_PULL_UP)>;
                      label = "Boot Button (Space SW25)";
                  };
              };
          };

          &zephyr_udc0 {
              status = "okay";
              cdc_acm_uart0: cdc_acm_uart0 {
                  compatible = "zephyr,cdc-acm-uart";
              };
          };
        '';
      in zmk-nix.legacyPackages.${system}.buildZephyrPackage {
        name = "walarc-mcuboot";
        src = configSrc;
        westRoot = "config";
        zephyrDepsHash = "sha256-kWUghcKdvd9Sd/kPtwBXJh7x3aA0Obg04CaOmzR01ms=";
        preConfigure = ''
          westBuildFlagsArray+=("-DBOARD_ROOT=$(readlink -f config)")
        '';
        westBuildFlags = [
          "-b" "walarc_left/nrf5340/cpuapp"
          "bootloader/mcuboot/boot/zephyr"
          "--"
          "-DCMAKE_POLICY_VERSION_MINIMUM=3.5"
          "-DKCONFIG_WARN_AS_ERROR=n"
          "-DWARN_ABOUT_NEW_CONFIGS=n"
          "-DOVERLAY_CONFIG=${mcubootConf}"
          "-DDTC_OVERLAY_FILE=${mcubootOverlay}"
        ];
        installPhase = ''
          runHook preInstall
          mkdir -p $out
          cp zephyr/zephyr.hex $out/mcuboot.hex
          cp zephyr/zephyr.bin $out/mcuboot.bin
          cp zephyr/zephyr.elf $out/mcuboot.elf
          runHook postInstall
        '';
      };

      flash = zmk-nix.packages.${system}.flash.override { firmware = walarc; };
      update = zmk-nix.packages.${system}.update;
    });

    devShells = forAllSystems (system: {
      default = zmk-nix.devShells.${system}.default.overrideAttrs (old: {
        nativeBuildInputs = (old.nativeBuildInputs or []) ++ [
          nixpkgs.legacyPackages.${system}.probe-rs-tools
          nixpkgs.legacyPackages.${system}.openocd
          nixpkgs.legacyPackages.${system}.smpmgr
        ];
      });
    });
  };
}
