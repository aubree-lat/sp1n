#!/system/bin/sh
# Android, root. The place for Arch: one pinned file on /data, used below Android's encryption.
#   state | clear | make GB | map | open | check MB SHA256 | finish [SETTINGS] | close | remove
D=${SP1N_PLACE:-/data/arch-mainline}; F=$D/spot; T=/data/local/tmp; B=/data/adb/ksu/bin/busybox; N=arch-spot
P=$(readlink -f /dev/block/by-name/userdata); K=${P##*/}
start=$(($(cat /sys/class/block/$K/start) / 8)); size=$(($(cat /sys/class/block/$K/size) / 8))
fail() { echo "FAILED: $*"; exit 1; }
map() {  # "limits START COUNT" and the parts, in blocks of 4096 bytes on sda
    $T/spot map $F > $T/spot.txt || return 1
    echo "limits $start $size"; $B awk -v s=$start '{printf "%.0f %.0f\n", s + $1 / 4096, $2 / 4096}' $T/spot.txt
}
join() { # the same blocks as one disk, without Android's encryption
    dmctl delete $N 2>/dev/null; map > $T/spot.map || fail map
    set --; at=0
    while read a n; do [ "$a" = limits ] && continue; set -- "$@" linear $at $((n * 8)) $P $(((a - start) * 8)); at=$((at + n * 8)); done < $T/spot.map
    dmctl create $N "$@" || fail "dmctl create"; DEV=$(dmctl getpath $N); [ -b "$DEV" ] || fail "no device"
}
dev() { DEV=$(dmctl getpath $N 2>/dev/null); [ -b "$DEV" ] || fail "the place is not open"; }
case "$1" in
make) [ -e $F ] && fail "$F exists"; mkdir -p $D && chmod 700 $D && touch $D/unfinished && $T/spot make $F $2 && map > /dev/null && echo "parts: $(map | grep -vc limits)" || fail "making the place";;
map) map;;
clear) [ -e $D/unfinished ] || fail "nothing unfinished here"; pidof spot > /dev/null && fail "still being reserved, try again in a minute"   # only what a broken setup left
    dmctl delete $N 2>/dev/null; rm -f $F $D/unfinished; echo cleared;;
open) [ -e $F ] || fail "no place yet"; [ -e $D/unfinished ] || fail "there is a finished arch in it, nothing is written"; join; echo "device $DEV";;                # the laptop then writes the image into it
check) dev; sync; echo 3 > /proc/sys/vm/drop_caches                                # what really is on the storage now
    s=$($B dd if=$DEV bs=1048576 count=$2 2>/dev/null | sha256sum | cut -c1-64); [ "$s" = "$3" ] || fail "the copy differs"; echo "compared: identical";;
finish) dev; e2fsck -fy $DEV > $T/fsck1 2>&1; r=$?; [ $r -gt 1 ] && fail "copy is damaged: $(tail -1 $T/fsck1)"
    resize2fs $DEV > $T/fsck1 2>&1 || fail "stretching: $(tail -1 $T/fsck1)"; tune2fs -L arch-s23 -U random $DEV > /dev/null || fail tune2fs
    M=$D/look; mkdir -p $M; $B mount -t ext4 -o rw,nosuid,nodev $DEV $M || fail mount
    sh $T/arch-settings.sh $M "$2"; r=$?; sync; $B umount $M || fail "still busy"; rmdir $M; [ $r = 0 ] || fail settings
    e2fsck -fn $DEV > $T/fsck1 2>&1 || fail "check after writing: $(tail -1 $T/fsck1)"; rm -f $T/fsck1; dmctl delete $N; rm -f $D/unfinished; sync; echo "arch is in place";;
state) if [ -e $D/unfinished ]; then echo place=unfinished; elif [ -e $F ]; then echo place=finished; else echo place=none; fi; df -k /data | tail -1;;
close) dmctl delete $N 2>/dev/null; echo closed;;
remove) dmctl delete $N 2>/dev/null; rm -f $F $D/unfinished && rmdir $D; echo "removed, the room is free again";;
*) echo "say: make GB | map | open | check MB SHA256 | finish [SETTINGS] | close | remove"; exit 2;;
esac
