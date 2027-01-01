#!/bin/bash
# Laptop: sp1n-run.sh go    stops One UI and jumps into linux 7.4; Android returns only by a restart. sp1n.py calls this.
# FILES: the unpacked download and firmware.cpio from the setup; logs go to LOGS.
[ "$1" = go ] || { echo "say: sp1n-run.sh go"; exit 2; }
H=$(dirname "$(readlink -f "$0")"); D=${SP1N_DATA:-$HOME/.local/share/sp1n}; F=$D/files; W=$D/run; mkdir -p "$W"; chmod 700 "$D"
exec > >(tee "$W/run-$(date +%m%d-%H%M%S).log") 2>&1
"$H/phone-check.sh" || exit  # before anything on the phone changes
for f in Image startup.cpio.xz qkx23.ko fbprobe.ko fbsetup spot ld-linux-aarch64.so.1 libc.so.6 libdrm.so.2 firmware.cpio; do [ -s "$F/$f" ] || { echo "missing: $f, run the first-time setup"; exit 1; }; done
export QKX_JUMP=1  # the core that jumps. Linux goes without core 0: starting it resets the phone
export QKX_WINDOW=0x2000000 QKX_MEM_ENTRIES=4096 QKX_ARGS="${QKX_ARGS-qkx_s23.pet_seconds=100}" SP1N_IMAGE=$F/Image SP1N_STARTUP=$W/startup
K=qkx23; ANY=; [ "$SP1N_SKIP_PHONE_CHECK" = 1 ] && ANY="any_board=1"
CLAIM="$ANY jump_cpu=$QKX_JUMP claim_mb=8000 claim_min_mb=128 claim_keep_mb=300 claim_passes=4 claim_cma=1 claim_lo=0x80000000 claim_hi=0xa00000000 harvest_min_order=4 harvest_keep_mb=150"
set -e; T=/data/local/tmp; su() { adb shell "su -c \"$1\""; }
# this phone's firmware first (not packed), then everything else: the kernel reads one archive after the other
cat "$F/firmware.cpio" "$F/startup.cpio.xz" > "$W/startup"
# leftovers that belong to root cannot be replaced by adb: root removes the files that are copied now, nothing else
su "cd $T && rm -f qkx-Image qkx-initramfs qkx-boot.dtb fbsetup2 fbsetup2.log $K.ko fbprobe.ko spot ld-linux-aarch64.so.1 libc.so.6 libdrm.so.2 qkx-fb.sh ram-stop.sh ram-look.sh arch-spot.sh"
adb push -q "$F/Image" $T/qkx-Image; adb push -q "$W/startup" $T/qkx-initramfs; adb push -q "$F/fbsetup" $T/fbsetup2
adb push -q "$F/$K.ko" "$F/fbprobe.ko" "$F/spot" "$F/ld-linux-aarch64.so.1" "$F/libc.so.6" "$F/libdrm.so.2" "$H/phone/qkx-fb.sh" "$H/phone/ram-stop.sh" "$H/phone/arch-spot.sh" $T/; adb shell chmod 755 $T/fbsetup2 $T/spot $T/ld-linux-aarch64.so.1
su "rm -f $T/qkx-fb.log; nohup sh $T/qkx-fb.sh > $T/qkx-fb.log 2>&1 < /dev/null &"
for _ in $(seq 60); do sleep 1; su "cat $T/qkx-fb.log" | grep -q FB-DONE && break; done
su "cat $T/qkx-fb.log"
su "cat $T/fbsetup2.log" | grep -q READY || { echo "display setup failed; not jumping"; exit 1; }
FB=$(su "cat $T/qkx-fb.log" | sed -n 's/.*fbprobe: fd.*phys=\(0x[0-9a-f]*\).*/\1/p' | tail -1); [ -n "$FB" ] || { echo "no framebuffer address"; exit 1; }
echo "framebuffer $FB"
su "dmesg -c > /dev/null; insmod $T/$K.ko $ANY ram_scan=1 claim_lo=0x8c0000000 claim_hi=0xa00000000; rmmod $K 2>/dev/null; dmesg" > "$W/scan.txt" || true
BASES=$(python3 - "$W/scan.txt" <<'P'
import os,re,sys
W=int(os.environ['QKX_WINDOW'],0)
runs=[(int(a,16),int(b,16)) for a,b,t in re.findall(r'scan run \[([0-9a-f]+),([0-9a-f]+)\) blocks=\d+ type=(\d+)',open(sys.argv[1]).read()) if t=='1']
c=[a for lo,hi in runs for a in range(lo,hi-W+1,0x1000000)]
c.sort(key=lambda a:(a!=0x8c3c00000,a)); step=max(1,len(c)//25); print(*[hex(a) for a in ([c[0]] if c else [])+c[1::step]])
P
)
[ -n "$BASES" ] || { echo "no memory window in the scan"; exit 1; }
for B in $BASES; do
  R=$(su "dmesg -c > /dev/null; insmod $T/$K.ko $ANY validate_ram=1 ram_base=$B ram_bytes=$QKX_WINDOW; rmmod $K 2>/dev/null; dmesg" | grep -E 'RAM validation result|pageblock' || true)
  echo "$R" | grep -q 'result=0 ' && [ "$(echo "$R" | grep -c 'type=1')" = $((QKX_WINDOW / 0x400000)) ] && { BASE=$B; break; }
done
[ -n "$BASE" ] || { echo "no usable memory window"; exit 1; }; echo "payload base $BASE"
# Where Arch's pinned file lies, asked anew each time; without it linux keeps the whole storage read only.
unset QKX_MAP
if su "[ -e /data/arch-mainline/spot ] && sync && sh $T/arch-spot.sh map 2>/dev/null" > "$W/spot.map" && [ "$(grep -c . "$W/spot.map")" -gt 1 ]; then
  export QKX_MAP=$W/spot.map; echo "arch's place: $(grep -vc limits "$W/spot.map") parts"; else echo "no place for arch, storage stays read only"; fi
python3 "$H/gen.py" "$W/qkx-boot.dtb" "$FB" "$BASE" --usb; adb push -q "$W/qkx-boot.dtb" $T/qkx-boot.dtb
for p in "$F/Image|qkx-Image" "$W/startup|qkx-initramfs" "$W/qkx-boot.dtb|qkx-boot.dtb"; do
  [ "$(md5sum < "${p%|*}" | cut -c1-32)" = "$(su "md5sum $T/${p#*|}" | cut -c1-32)" ] || { echo "${p#*|} differs on the phone"; exit 1; }; done
# stop Android parts nobody needs, then claim the memory once for show; all of it goes back before the jump
printf '%s\n' 'cd /data/local/tmp; sh ram-stop.sh' \
  'sync; echo 3 > /proc/sys/vm/drop_caches; echo 1 > /proc/sys/vm/compact_memory; grep -E "MemFree|CmaFree|AnonPages|Slab" /proc/meminfo; dmesg -c > /dev/null' \
  "insmod $T/$K.ko payload_base=$BASE $CLAIM; echo claimed: \$?; grep MemFree /proc/meminfo; rmmod $K; echo returned: \$?; grep MemFree /proc/meminfo; dmesg | grep -E 'claim|harvest|census|tried|left to|staging' | grep -v 'extra \['" > "$W/ram-look.sh"
adb push -q "$W/ram-look.sh" $T/ram-look.sh; su "sh $T/ram-look.sh" 2>&1 | cut -c1-220; su "lsmod" | grep -q "^$K " && { echo "the loader did not unload; not jumping"; exit 1; }
# a page of the new kernel's place can be in use for a moment: tried again
echo "$(date +%T) jumping"; su "sync; echo 3 > /proc/sys/vm/drop_caches; nohup sh -c 'for i in 1 2 3 4 5 6; do echo try \\\$i; insmod $T/$K.ko execute=1 stage2_verified=1 payload_base=$BASE $CLAIM skip_prepare=1 keep_watchdog=1; sleep 1; echo 1 > /proc/sys/vm/compact_memory; done' > $T/qkx-jump.log 2>&1 < /dev/null &" || true
sleep 20; adb get-state 2>&1 || true; timeout 5 adb shell "su -c \"cat $T/qkx-jump.log; dmesg | grep quest_kexec | tail -5\"" 2>&1 | cut -c1-200 || true
echo "$(date +%T) end of run script"
