#!/bin/bash
# Looks whether this computer has what sp1n needs, then opens the menu; the first-time setup is in there.
cd "$(dirname "$(readlink -f "$0")")" || exit 1
declare -A arch=([adb]=android-tools [dtc]=dtc [zstd]=zstd [openssl]=openssl [python3]=python [tar]=tar)
declare -A debian=([adb]=adb [dtc]=device-tree-compiler [zstd]=zstd [openssl]=openssl [python3]=python3 [tar]=tar)
declare -A fedora=([adb]=android-tools [dtc]=dtc [zstd]=zstd [openssl]=openssl [python3]=python3 [tar]=tar)
if command -v pacman > /dev/null; then declare -n names=arch; get="sudo pacman -S --needed"
elif command -v apt > /dev/null; then declare -n names=debian; get="sudo apt install"
elif command -v dnf > /dev/null; then declare -n names=fedora; get="sudo dnf install"; else declare -n names=arch; get="install these:"; fi
need=(); for t in adb dtc zstd openssl python3 tar; do command -v $t > /dev/null || need+=("${names[$t]}"); done
if [ ${#need[@]} -gt 0 ]; then
  echo "missing: ${need[*]}"
  if [ "$get" = "install these:" ]; then echo "install them and run this again"; exit 1; fi
  read -rp "run '$get ${need[*]}'? [y/N] " a; [ "$a" = y ] || exit 1; $get "${need[@]}" || exit 1
fi
python3 -c 'import sys, curses; sys.exit(sys.version_info < (3, 9))' || { echo "python 3.9 or newer with curses is needed"; exit 1; }
have=$(df -Pk "$HOME" | awk 'NR == 2 { print int($4 / 1048576) }'); [ "$have" -ge 3 ] || { echo "3 gb of free room are needed here, there are $have"; exit 1; }
# the shell on the phone comes over a serial port, which belongs to a group on most systems
g=$(stat -c %G /dev/ttyS0 2>/dev/null || echo uucp)
if [ "$(id -u)" != 0 ] && ! id -nG | grep -qw "$g" && ! grep -qs ttyACM /etc/udev/rules.d/*; then
  echo "note: if the menu cannot reach the phone's shell later: sudo usermod -aG $g \$USER, then log in again"; read -rp "enter to go on "; fi
exec python3 sp1n.py "$@"
