#!/bin/bash
# Is this the phone and the Android build the loader was made for? Only looks. Exit 0: go on, 3: refused, 1: no answer.
# This is the ONLY real check: the loader brings no symbol versions, so Android would load it on other builds too, where it then
# writes to the wrong places in memory. SP1N_SKIP_PHONE_CHECK=1 goes on anyway.
WANT_MODEL='SM-S918'; WANT_KERNEL='5.15.197-android13-8-34343818-abS918USQU8GZIF'
MODEL=$(adb shell getprop ro.product.model | tr -d '\r'); KERNEL=$(adb shell uname -r | tr -d '\r')
[ -n "$MODEL" ] && [ -n "$KERNEL" ] || { echo "phone check: the phone does not answer"; exit 1; }
bad=0
[[ $MODEL == "$WANT_MODEL"* ]] || { echo "phone check: this is a $MODEL, made for: $WANT_MODEL (galaxy s23 ultra)"; bad=1; }
[ "$KERNEL" = "$WANT_KERNEL" ] || { echo "phone check: kernel $KERNEL, made for: $WANT_KERNEL"; bad=1; }
[ $bad = 0 ] && { echo "phone check: ok"; exit 0; }
[ "$SP1N_SKIP_PHONE_CHECK" = 1 ] && { echo "phone check: SKIPPED, going on at your own risk"; exit 0; }
echo "phone check: refused, nothing was changed"; exit 3
