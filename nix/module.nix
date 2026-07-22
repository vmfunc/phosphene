{ config, lib, pkgs, ... }:

let
  cfg = config.hardware.phosphene;
in
{
  options.hardware.phosphene = {
    enable = lib.mkEnableOption "phosphene CRT console post-processing";

    package = lib.mkOption {
      type = lib.types.package;
      default = pkgs.callPackage ./package.nix {
        kernel = config.boot.kernelPackages.kernel;
      };
      defaultText = lib.literalExpression
        "phosphene built against config.boot.kernelPackages";
      description = "phosphene kernel module package.";
    };

    preset = lib.mkOption {
      type = lib.types.enum [ "off" "trinitron" "vt220" "navi" ];
      default = "trinitron";
      description = "Effect preset selected at module load.";
    };

    enabled = lib.mkOption {
      type = lib.types.bool;
      default = false;
      description = "Start with effects on instead of bypass.";
    };

    outputFb = lib.mkOption {
      type = lib.types.str;
      default = "auto";
      description = "Output target: auto, fbN, sysfb or phys:ADDR:WxH:PITCH.";
    };

    mode = lib.mkOption {
      type = lib.types.enum [ "shadow" "inplace" ];
      default = "shadow";
      description = "shadow registers /dev/fbN; inplace wraps the target fb.";
    };

    refreshHz = lib.mkOption {
      type = lib.types.ints.between 1 240;
      default = 60;
      description = "Worker rate; runtime-tunable via sysfs afterwards.";
    };

    sysrqKey = lib.mkOption {
      type = lib.types.str;
      default = "a";
      description = "Sysrq key that toggles bypass, \"0\" disables.";
    };
  };

  config = lib.mkIf cfg.enable {
    boot.extraModulePackages = [ cfg.package ];
    boot.kernelModules = [ "phosphene" ];
    boot.extraModprobeConfig = ''
      options phosphene preset=${cfg.preset} output_fb=${cfg.outputFb} mode=${cfg.mode} refresh_hz=${toString cfg.refreshHz} sysrq_key=${cfg.sysrqKey}${lib.optionalString cfg.enabled " enabled=1"}
    '';
  };
}
