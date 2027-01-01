#!/system/bin/sh
# Android, root: gathers this phone's own firmware, read only, into the folder $1 for the laptop to fetch.
O=$1; rm -rf $O; mkdir -p $O; find_fw() { for d in /vendor/firmware /vendor/firmware_mnt/image /odm/firmware; do [ -f $d/$1 ] && { cp $d/$1 $O/${2:-$1}; return; }; done; echo "missing: $1"; }
find_fw kiwi/bdwlan.elf board.bin; find_fw kiwi/regdb.bin regdb.bin
for f in a740_sqe.fw gmu_gen70200.bin a740_zap.mdt a740_zap.b00 a740_zap.b01 a740_zap.b02; do find_fw $f; done
for a in bot rcv; do for e in wmfw bin; do find_fw cs35l43-$a-dsp1-spk-prot.$e; done; done
for n in rdc vsc isc; do echo "$n $(cat /efs/cirrus/${n}_cal) $(cat /efs/cirrus/${n}_cal_r)"; done > $O/speakers 2>/dev/null
chmod -R a+rX $O; chcon -R u:object_r:shell_data_file:s0 $O 2>/dev/null; echo gathered
