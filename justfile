set shell := ["bash", "-uc"]

kdir := env_var_or_default("KDIR", `echo /lib/modules/$(uname -r)/build`)
sysfs := "/sys/kernel/phosphene"
checkpatch_url := "https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/plain/scripts/checkpatch.pl?h=v6.12"
spelling_url := "https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/plain/scripts/spelling.txt?h=v6.12"
const_structs_url := "https://git.kernel.org/pub/scm/linux/kernel/git/stable/linux.git/plain/scripts/const_structs.checkpatch?h=v6.12"

default:
    @just --list

build:
    make KDIR={{kdir}}

clean:
    make clean KDIR={{kdir}}

# needs root
load *args: build
    sudo insmod phosphene.ko {{args}}
    @echo "now map a console: just bind 1"

# needs root
unload:
    -just bind-back
    sudo rmmod phosphene

# needs root
reload *args:
    just clean
    -just unload
    just load {{args}}

# map console N (default: all) to the phosphene fb; needs root
bind con="-1":
    #!/usr/bin/env bash
    set -euo pipefail
    fb=$(grep -l phosphene /sys/class/graphics/fb*/name | sed 's|.*fb\([0-9]*\)/.*|\1|')
    sudo python3 - "$fb" {{con}} <<'EOF'
    import fcntl, struct, sys
    FBIOPUT_CON2FBMAP = 0x4610
    fb, con = int(sys.argv[1]), int(sys.argv[2])
    with open(f"/dev/fb{fb}", "r+b", buffering=0) as f:
        cons = range(1, 17) if con < 0 else [con]
        for c in cons:
            fcntl.ioctl(f, FBIOPUT_CON2FBMAP, struct.pack("II", c, fb))
    EOF

# map all consoles back to fb0; needs root
bind-back:
    sudo python3 -c 'import fcntl, struct; f = open("/dev/fb0", "r+b", buffering=0); [fcntl.ioctl(f, 0x4610, struct.pack("II", c, 0)) for c in range(1, 17)]'

on:
    echo 1 | sudo tee {{sysfs}}/enabled >/dev/null

off:
    echo 0 | sudo tee {{sysfs}}/enabled >/dev/null

toggle:
    #!/usr/bin/env bash
    set -euo pipefail
    v=$(cat {{sysfs}}/enabled)
    echo $((1 - v)) | sudo tee {{sysfs}}/enabled >/dev/null

preset name:
    echo {{name}} | sudo tee {{sysfs}}/preset >/dev/null

set knob value:
    echo {{value}} | sudo tee {{sysfs}}/{{knob}} >/dev/null

keepalive:
    echo 1 | sudo tee {{sysfs}}/keepalive >/dev/null

stats:
    watch -n1 cat {{sysfs}}/stats

# nixos demo vm: module preloaded, console pre-mapped, effects on
demo:
    nix run .#vm

# render a preset headlessly (no kernel): just render trinitron out.png
render preset="trinitron" out="preset.png" frames="1":
    make -C tools/render
    tools/render/render {{preset}} {{out}} {{frames}}

# boot a throwaway VM with the module; see README for the image it expects
vm image="phosphene-test.qcow2" *extra="": build
    #!/usr/bin/env bash
    set -euo pipefail
    if [ ! -f "{{image}}" ]; then
        echo "no {{image}}: any distro cloud/live image works, e.g.:"
        echo "  curl -LO https://cloud.debian.org/images/cloud/trixie/latest/debian-13-nocloud-amd64.qcow2"
        echo "  just vm debian-13-nocloud-amd64.qcow2"
        exit 1
    fi
    d=$(mktemp -d)
    cp phosphene.ko "$d"/
    qemu-system-x86_64 -enable-kvm -m 2G -vga std \
        -drive file={{image}},if=virtio,snapshot=on \
        -virtfs local,path="$d",mount_tag=phosphene,security_model=none \
        -serial mon:stdio \
        {{extra}}
    rm -rf "$d"

# grab the real framebuffer as a png
shot out="shot.png":
    #!/usr/bin/env bash
    set -euo pipefail
    read -r w h < <(tr ',' ' ' < /sys/class/graphics/fb0/virtual_size)
    sudo cat /dev/fb0 | convert -size "${w}x${h}" -depth 8 bgra:- -alpha off {{out}}
    echo "wrote {{out}}"

checkpatch:
    #!/usr/bin/env bash
    set -euo pipefail
    if [ ! -x scripts/checkpatch.pl ]; then
        mkdir -p scripts
        curl -sfo scripts/checkpatch.pl '{{checkpatch_url}}'
        curl -sfo scripts/spelling.txt '{{spelling_url}}'
        curl -sfo scripts/const_structs.checkpatch '{{const_structs_url}}'
        chmod +x scripts/checkpatch.pl
    fi
    # CONST_STRUCT: the inplace fb_ops copy is runtime-filled, cannot be const
    perl scripts/checkpatch.pl --strict --no-tree --ignore CONST_STRUCT -f *.c *.h

sparse:
    make sparse KDIR={{kdir}}

ci: checkpatch sparse build

nix-build:
    nix build .#phosphene
