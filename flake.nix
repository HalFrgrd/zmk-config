{
  description = "Walarc ZMK Firmware Configuration";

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
      default = firmware;

      firmware = zmk-nix.legacyPackages.${system}.buildSplitKeyboard {
        name = "walarc-firmware";

        src = nixpkgs.lib.sourceFilesBySuffices self [
          ".board" ".c" ".h" ".cmake" ".conf" ".defconfig" ".dts" ".dtsi"
          ".json" ".keymap" ".overlay" ".shield" ".yml" ".yaml" "_defconfig"
        ];

        board = "walarc_%PART%";

        # Update this hash after updating west.yml with: nix run .#update
        zephyrDepsHash = "";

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
        board = "walarc_left";
        zephyrDepsHash = "";
      };

      walarc_right = zmk-nix.legacyPackages.${system}.buildKeyboard {
        name = "walarc-right";
        src = nixpkgs.lib.sourceFilesBySuffices self [
          ".board" ".c" ".h" ".cmake" ".conf" ".defconfig" ".dts" ".dtsi"
          ".json" ".keymap" ".overlay" ".shield" ".yml" ".yaml" "_defconfig"
        ];
        board = "walarc_right";
        zephyrDepsHash = "";
      };

      flash = zmk-nix.packages.${system}.flash.override { inherit firmware; };
      update = zmk-nix.packages.${system}.update;
    });

    devShells = forAllSystems (system: {
      default = zmk-nix.devShells.${system}.default;
    });
  };
}
