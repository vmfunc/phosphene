{
  description = "CRT post-processing for the Linux framebuffer console";

  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs = { self, nixpkgs }:
    let
      systems = [ "x86_64-linux" "aarch64-linux" ];
      forAll = f: nixpkgs.lib.genAttrs systems
        (system: f nixpkgs.legacyPackages.${system});
      mkPhosphene = pkgs: kernelPackages:
        pkgs.callPackage ./nix/package.nix {
          kernel = kernelPackages.kernel;
        };
    in
    {
      packages = forAll (pkgs: rec {
        phosphene = mkPhosphene pkgs pkgs.linuxPackages;
        phosphene-6_6 = mkPhosphene pkgs pkgs.linuxPackages_6_6;
        phosphene-6_12 = mkPhosphene pkgs pkgs.linuxPackages_6_12;
        phosphene-latest = mkPhosphene pkgs pkgs.linuxPackages_latest;
        default = phosphene;
      } // nixpkgs.lib.optionalAttrs (pkgs.system == "x86_64-linux") {
        vm = self.nixosConfigurations.demo.config.system.build.vm;
      });

      # build against any kernel: phosphene.lib.mkPhosphene pkgs linuxPackages_zen
      lib.mkPhosphene = mkPhosphene;

      nixosModules.default = import ./nix/module.nix;

      nixosConfigurations.demo = nixpkgs.lib.nixosSystem {
        system = "x86_64-linux";
        modules = [
          "${nixpkgs}/nixos/modules/virtualisation/qemu-vm.nix"
          self.nixosModules.default
          ./nix/demo-vm.nix
        ];
      };

      devShells = forAll (pkgs:
        let
          kdev = pkgs.linuxPackages.kernel.dev;
          kver = pkgs.linuxPackages.kernel.modDirVersion;
        in
        {
          default = pkgs.mkShell {
            packages = with pkgs; [
              just
              gnumake
              gcc
              flex
              bison
              bc
              elfutils
              sparse
              perl
              python3
              qemu
              imagemagick
              curl
            ];
            KDIR = "${kdev}/lib/modules/${kver}/build";
          };
        });
    };
}
