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
  in {
    packages = forAllSystems (system: rec {
      default = walarc;
      firmware = walarc;

      # Walarc (Holyiot 20046 / nRF5340)
      walarc = zmk-nix.legacyPackages.${system}.buildSplitKeyboard {
        name = "walarc-firmware";

        src = nixpkgs.lib.sourceFilesBySuffices self [
          ".board" ".c" ".h" ".cmake" ".conf" ".defconfig" ".dts" ".dtsi"
          ".json" ".keymap" ".overlay" ".shield" ".yml" ".yaml" "_defconfig"
        ];

        board = "walarc_%PART%/nrf5340/cpuapp";
        zephyrDepsHash = "sha256-djyqrcKehPpjVqcYvTLojK9ILq2IcXRpwu3NFF725xc=";

        meta = {
          description = "Walarc Low Profile Split Keyboard Firmware (ZMK / nRF5340)";
          license = nixpkgs.lib.licenses.mit;
          platforms = nixpkgs.lib.platforms.all;
        };
      };

      walarc_left = zmk-nix.legacyPackages.${system}.buildKeyboard {
        name = "walarc-left";
        src = nixpkgs.lib.sourceFilesBySuffices self [
          ".board" ".c" ".h" ".cmake" ".conf" ".defconfig" ".dts" ".dtsi"
          ".json" ".keymap" ".overlay" ".shield" ".yml" ".yaml" "_defconfig"
        ];
        board = "walarc_left/nrf5340/cpuapp";
        zephyrDepsHash = "sha256-djyqrcKehPpjVqcYvTLojK9ILq2IcXRpwu3NFF725xc=";
      };

      walarc_right = zmk-nix.legacyPackages.${system}.buildKeyboard {
        name = "walarc-right";
        src = nixpkgs.lib.sourceFilesBySuffices self [
          ".board" ".c" ".h" ".cmake" ".conf" ".defconfig" ".dts" ".dtsi"
          ".json" ".keymap" ".overlay" ".shield" ".yml" ".yaml" "_defconfig"
        ];
        board = "walarc_right/nrf5340/cpuapp";
        zephyrDepsHash = "sha256-djyqrcKehPpjVqcYvTLojK9ILq2IcXRpwu3NFF725xc=";
      };

      # HAL9000 (nice!nano v2)
      hal9000 = zmk-nix.legacyPackages.${system}.buildSplitKeyboard {
        name = "hal9000-firmware";
        src = nixpkgs.lib.sourceFilesBySuffices self [
          ".board" ".c" ".h" ".cmake" ".conf" ".defconfig" ".dts" ".dtsi"
          ".json" ".keymap" ".overlay" ".shield" ".yml" ".yaml" "_defconfig"
        ];
        board = "nice_nano_v2";
        shield = "hal9000_%PART%";
        zephyrDepsHash = "sha256-djyqrcKehPpjVqcYvTLojK9ILq2IcXRpwu3NFF725xc=";
      };

      hal9000_dongle = zmk-nix.legacyPackages.${system}.buildKeyboard {
        name = "hal9000-dongle";
        src = nixpkgs.lib.sourceFilesBySuffices self [
          ".board" ".c" ".h" ".cmake" ".conf" ".defconfig" ".dts" ".dtsi"
          ".json" ".keymap" ".overlay" ".shield" ".yml" ".yaml" "_defconfig"
        ];
        board = "nice_nano_v2";
        shield = "hal9000_dongle";
        zephyrDepsHash = "sha256-djyqrcKehPpjVqcYvTLojK9ILq2IcXRpwu3NFF725xc=";
      };

      flash = zmk-nix.packages.${system}.flash.override { firmware = walarc; };
      update = zmk-nix.packages.${system}.update;
    });

    devShells = forAllSystems (system: {
      default = zmk-nix.devShells.${system}.default;
    });
  };
}
