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

      # Walarc (Holyiot 20046 / nRF5340)
      walarc = (zmk-nix.legacyPackages.${system}.buildSplitKeyboard {
        name = "walarc-firmware";
        src = configSrc;
        board = "walarc_%PART%/nrf5340/cpuapp";
        zephyrDepsHash = "sha256-djyqrcKehPpjVqcYvTLojK9ILq2IcXRpwu3NFF725xc=";
        extraCmakeFlags = [ "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" ];
        installPhase = ''
          runHook preInstall
          mkdir -p $out
          cp zephyr/zmk.hex $out/zmk.hex
          cp zephyr/zmk.bin $out/zmk.bin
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
        '';
      });

      walarc_left = zmk-nix.legacyPackages.${system}.buildKeyboard {
        name = "walarc-left";
        src = configSrc;
        board = "walarc_left/nrf5340/cpuapp";
        zephyrDepsHash = "sha256-djyqrcKehPpjVqcYvTLojK9ILq2IcXRpwu3NFF725xc=";
        extraCmakeFlags = [ "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" ];
        installPhase = ''
          runHook preInstall
          mkdir -p $out
          cp zephyr/zmk.hex $out/walarc_left.hex
          cp zephyr/zmk.bin $out/walarc_left.bin
          cp zephyr/zmk.elf $out/walarc_left.elf
          runHook postInstall
        '';
      };

      walarc_right = zmk-nix.legacyPackages.${system}.buildKeyboard {
        name = "walarc-right";
        src = configSrc;
        board = "walarc_right/nrf5340/cpuapp";
        zephyrDepsHash = "sha256-djyqrcKehPpjVqcYvTLojK9ILq2IcXRpwu3NFF725xc=";
        extraCmakeFlags = [ "-DCMAKE_POLICY_VERSION_MINIMUM=3.5" ];
        installPhase = ''
          runHook preInstall
          mkdir -p $out
          cp zephyr/zmk.hex $out/walarc_right.hex
          cp zephyr/zmk.bin $out/walarc_right.bin
          cp zephyr/zmk.elf $out/walarc_right.elf
          runHook postInstall
        '';
      };

      # HAL9000 (nice!nano v2)
      hal9000 = zmk-nix.legacyPackages.${system}.buildSplitKeyboard {
        name = "hal9000-firmware";
        src = configSrc;
        board = "nice_nano_v2";
        shield = "hal9000_%PART%";
        zephyrDepsHash = "sha256-djyqrcKehPpjVqcYvTLojK9ILq2IcXRpwu3NFF725xc=";
      };

      hal9000_dongle = zmk-nix.legacyPackages.${system}.buildKeyboard {
        name = "hal9000-dongle";
        src = configSrc;
        board = "nice_nano_v2";
        shield = "hal9000_dongle";
        zephyrDepsHash = "sha256-djyqrcKehPpjVqcYvTLojK9ILq2IcXRpwu3NFF725xc=";
      };

      # Network Core BLE Controller (hci_ipc for nRF5340)
      cpunet = zmk-nix.legacyPackages.${system}.buildZephyrPackage {
        name = "hci-ipc";
        src = configSrc;
        westRoot = "config";
        zephyrDepsHash = "sha256-djyqrcKehPpjVqcYvTLojK9ILq2IcXRpwu3NFF725xc=";
        westBuildFlags = [
          "-b" "nrf5340dk/nrf5340/cpunet"
          "zephyr/samples/bluetooth/hci_ipc"
          "--"
          "-DCMAKE_POLICY_VERSION_MINIMUM=3.5"
        ];
        installPhase = ''
          runHook preInstall
          mkdir -p $out
          cp zephyr/zephyr.hex $out/hci_ipc.hex
          cp zephyr/zephyr.hex $out/hci_rpmsg.hex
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
        ];
      });
    });
  };
}
