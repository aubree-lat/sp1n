#!/system/bin/sh
# Stops Android parts nobody needs any more just before the jump, so Linux gets their memory. Nothing is disabled: a restart brings all of it back.
# Kept on purpose: adbd, root, vold, keystore, the display's helpers, Wi-Fi, Bluetooth, power, charging, temperature and the modem's helpers.
L="audioserver cameraserver media mediaextractor mediametrics media.swcodec statsd incidentd logd
sec-camera-provider vendor.camera-provider-2-7-ext zygote_next vendor.fingerprint-default sec-biometrics-face-aidl
vendor-qti-media-c2-hal-1-0 samsung-software-media-c2-hal-1-0 vendor.media.omx vendor.audio-hal vendor.secaudiohal-aidl
vendor.drm-widevine-hal vendor.drm-clearkey-service vendor.nfc_hal_service uwb_hal_service gnss_service loc_launcher
vendor.sensors-hal-multihal factory_ssc sec-vibrator-aidl vendor.trustedui-1-0 vendor.trusteduilistener vendor.secure_element_hal_service hdcp_hal
vendor.cnss_diag vendor.cnss_dumpcollector vendor.diag-router vendor.qwesd vendor.qms vendor.qcc-vendor qccsyshal vendor.ssgtzd emservice
traced traced_probes storaged pageboostd perfservice perfmond perfsdkserver perf-hal-2-3 vendor.samsung.hardware.hyper-default ewlogd dsmsd gpu heatmap
vendor.atrace-hal-1-0 cass hermesd vendor.hermes-default kgtaserv vendor.shsusrd spqr_service imsd vendor.atfwd vendor.dataadpl vendor.dspservice
proca sec-sysinput-1-3 engmode_hal vendor.qti.hardware.memtrack vendor.samsung.hardware.light-default vendor.capabilityconfigstore hidl_memory drk_hal
credstore gatekeeperd installd update_engine"
for s in $L; do [ "$(getprop init.svc.$s)" = running ] && setprop ctl.stop $s; done
P=$(pidof shizako_server shizuku_server); [ -n "$P" ] && kill $P
sleep 3; k=; for s in $L; do case "$(getprop init.svc.$s)" in running|restarting) k="$k $s";; esac; done; echo "still running:${k:- none}"
# the compressed swap is almost empty here, but its tables cost 100 MB
if grep -q zram0 /proc/swaps; then swapoff /dev/block/zram0 && echo 1 > /sys/block/zram0/reset && echo "swap off"; fi
true
