#!/bin/bash
# build-image.sh WORKDIR: a clean Arch Linux ARM with Plasma Mobile, as arch.img.zst. Needs no root, only user namespaces (kernel 6.7
# or newer), /etc/subuid, and qemu-aarch64-static (QEMU=path, default: from PATH). Nothing of the building computer goes into it.
set -e; HERE=$(dirname "$(readlink -f "$0")"); mkdir -p "$1"; W=$(readlink -f "$1"); cd "$W"
QEMU=$(readlink -f "${QEMU:-$(command -v qemu-aarch64-static)}"); [ -x "$QEMU" ] || { echo "qemu-aarch64-static is missing"; exit 1; }
KEY=68B3537F39A313B3E574D06777193F152BDBE6A6; T=ArchLinuxARM-aarch64-latest.tar.gz; U=http://os.archlinuxarm.org/os/$T
[ -e $T ] || { curl -fL -o $T.part $U; curl -fLO $U.sig; mv $T.part $T; }
mkdir -p gh; chmod 700 gh; gpg -q --homedir gh --list-keys $KEY > /dev/null 2>&1 || gpg -q --homedir gh --keyserver hkps://keyserver.ubuntu.com --recv-keys $KEY
gpg --homedir gh --status-fd 1 --verify $T.sig $T 2> /dev/null | grep -q "^\[GNUPG:\] VALIDSIG $KEY" || { echo "bad signature on $T"; exit 1; }
export W HERE QEMU T
exec unshare --map-auto --map-root-user --mount --pid --fork --mount-proc bash -e "$HERE/inside-ns.sh"
