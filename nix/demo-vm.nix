# Throwaway VM with phosphene preloaded: nix run .#vm (or just demo).
# EFI boot so the guest gets a BOOTFB scanout for the sysfb backend.
{ pkgs, lib, ... }:

{
  system.stateVersion = "25.11";

  hardware.phosphene = {
    enable = true;
    preset = "trinitron";
    enabled = true;
  };

  virtualisation = {
    memorySize = 2048;
    useEFIBoot = true;
  };

  boot.kernelParams = [ "console=ttyS0" "console=tty1" ];

  services.getty.autologinUser = "root";
  environment.systemPackages = [ pkgs.python3 ];

  # map the consoles to phosphenefb once it exists, then paint something
  # worth warping
  systemd.services.phosphene-demo = {
    wantedBy = [ "multi-user.target" ];
    after = [ "getty@tty1.service" ];
    serviceConfig.Type = "oneshot";
    path = [ pkgs.python3 pkgs.gnugrep pkgs.gnused ];
    script = ''
      for _ in $(seq 30); do
        fb=$(grep -l phosphenefb /sys/class/graphics/fb*/name 2>/dev/null \
             | sed 's|.*fb\([0-9]*\)/.*|\1|') && [ -n "$fb" ] && break
        sleep 1
      done
      [ -n "$fb" ] || { echo "phosphene fb never appeared" >&2; exit 1; }

      python3 - "$fb" <<'EOF'
      import fcntl, struct, sys
      fb = int(sys.argv[1])
      with open(f"/dev/fb{fb}", "r+b", buffering=0) as f:
          for con in range(1, 7):
              fcntl.ioctl(f, 0x4610, struct.pack("II", con, fb))
      EOF

      sleep 1
      {
        printf '\n  '
        for i in 0 1 2 3 4 5 6 7; do printf '\033[3%dm||||\033[0m' "$i"; done
        printf '\n\n  phosphene: this console is a cathode ray tube now\n\n'
        dmesg | grep phosphene: || true
        printf '\n'
        cat /sys/kernel/phosphene/stats
      } > /dev/tty1
      echo PHOSPHENE-DEMO-READY > /dev/ttyS0
    '';
  };
}
