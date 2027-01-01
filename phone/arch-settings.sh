#!/system/bin/sh
# Android, root: arch-settings.sh MOUNTED [SETTINGS]. This phone's own firmware and the owner's settings, into the fresh Arch.
M=$1; S=$2; bad() { echo "FAILED: $*"; exit 1; }
[ -d $M/etc ] && [ -d $M/home/phone ] || bad "$M is not arch"
A=$M/opt/qkx/adsp; mkdir -p $A; chmod 755 $M/opt $M/opt/qkx $A
for d in ${SP1N_ADSP:-/vendor/firmware_mnt/image /vendor/firmware}; do for f in $d/adsp*; do [ -f "$f" ] && [ ! -e "$A/${f##*/}" ] && cp "$f" $A/; done; done
[ -s $A/adsp.mdt ] && chmod 644 $A/* && echo "audio firmware: $(ls $A | wc -l) files" || echo "audio firmware: not found, there will be no sound"
[ -n "$S" ] || exit 0
[ -s "$S" ] || bad "no settings"
get() { sed -n "s/^$1=//p" "$S"; }
H=$(get password); case "$H" in \$6\$*) ;; *) bad "no password";; esac
sed "s|^phone:[^:]*:|phone:$H:|" $M/etc/shadow > $M/etc/shadow.new && grep -q '^phone:\$6\$' $M/etc/shadow.new && cat $M/etc/shadow.new > $M/etc/shadow || bad password
rm -f $M/etc/shadow.new
Z=$(get timezone); [ -n "$Z" ] && [ -f "$M/usr/share/zoneinfo/$Z" ] && ln -sfn "/usr/share/zoneinfo/$Z" $M/etc/localtime
K=$(get sshkey); if [ -n "$K" ]; then mkdir -p $M/home/phone/.ssh; echo "$K" > $M/home/phone/.ssh/authorized_keys; chmod 700 $M/home/phone/.ssh; chmod 600 $M/home/phone/.ssh/authorized_keys; chown -R 5500:5500 $M/home/phone/.ssh; fi
echo "settings: written"
