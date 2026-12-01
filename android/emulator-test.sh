#!/bin/bash
# Starts the app, then a fake partner talks to it over UDP and checks that packets flow both ways.
set -x
PEER="python3 core/tests/peer.py hostbuild/libporuch.so 127.0.0.1 test-code-1 -"
adb install -r -g debug.apk || exit 1
adb logcat -c
adb shell am start -W -n app.poruch/.MainActivity --es testCode test-code-1
sleep 12
adb emu redir add udp:47800:47800
$PEER 15; R=$?
$PEER 12 &
sleep 6; adb exec-out screencap -p > shot1.png; wait
adb shell input keyevent KEYCODE_HOME; sleep 2; adb shell input keyevent KEYCODE_SLEEP; sleep 5
$PEER 10; R2=$?
adb shell input keyevent KEYCODE_WAKEUP; adb shell wm dismiss-keyguard; adb shell am start -n app.poruch/.MainActivity; sleep 2
adb shell input swipe 500 1800 500 300; sleep 1; adb exec-out screencap -p > shot2.png
adb logcat -d > logcat.txt
grep -E "FATAL EXCEPTION|Fatal signal" -A20 logcat.txt | head -60
adb shell dumpsys activity services app.poruch | grep -E "isForeground|foregroundServiceType"
echo "foreground=$R background=$R2"
! grep -q "Process: app.poruch" logcat.txt && [ $R = 0 ] && [ $R2 = 0 ]
