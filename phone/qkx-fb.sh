#!/system/bin/sh
# Stops One UI, closes softdog and leaves the panel showing one buffer whose address mainline is given.
cd /data/local/tmp; echo $$ > /sys/fs/cgroup/cgroup.procs 2>/dev/null
echo qkx > /sys/power/wake_lock
# Mainline expects the storage chip awake, at full speed (300 MHz), with its supplies on.
U=/sys/devices/platform/soc/1d84000.ufshc
echo on > $U/power/control; for f in clkscale_enable clkgate_enable auto_hibern8; do echo 0 > $U/$f; done
echo "storage awake: $(cat $U/power/control $U/power/runtime_status $U/clkscale_enable $U/clkgate_enable $U/auto_hibern8 | tr '\n' ' ')"
( while :; do for s in zygote zygote_secondary surfaceflinger vendor.qti.hardware.display.composer; do
    case "$(getprop init.svc.$s)" in running|restarting) setprop ctl.stop $s;; esac; done; sleep 0.2; done ) & KEEP=$!
n=0; while { pidof surfaceflinger || pidof system_server; } >/dev/null && [ $n -lt 80 ]; do sleep 0.1; n=$((n+1)); done
echo "one ui gone after $n tries: '$(pidof system_server surfaceflinger)'"
n=0; until (printf V > /dev/watchdog) 2>/dev/null; do sleep 0.3; n=$((n+1)); [ $n -gt 100 ] && { echo "softdog still busy"; break; }; done
echo "softdog closed after $n tries"; sleep 1
rmmod fbprobe 2>/dev/null; rm -f fbsetup2.log
setsid ./ld-linux-aarch64.so.1 --library-path /data/local/tmp ./fbsetup2 > fbsetup2.log 2>&1 < /dev/null &
sleep 3; echo 200 > /sys/class/backlight/panel0-backlight/brightness
cat fbsetup2.log; echo "brightness $(cat /sys/class/backlight/panel0-backlight/brightness) of $(cat /sys/class/backlight/panel0-backlight/max_brightness)"
dmesg | grep 'fbprobe: fd' | tail -1; echo FB-DONE
wait $KEEP
