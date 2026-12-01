#!/bin/bash
set -x
cmake -S core -B hostbuild -DPORUCH_TESTS=ON -DCMAKE_BUILD_TYPE=Release > /dev/null && cmake --build hostbuild -j4 > /dev/null || exit 1
python3 -m venv v && v/bin/pip -q install numpy
ID=$(xcrun simctl list devices available | grep -E "iPhone 16 \(" | head -1 | grep -oE "[0-9A-F-]{36}")
[ -n "$ID" ] || ID=$(xcrun simctl list devices available | grep iPhone | head -1 | grep -oE "[0-9A-F-]{36}")
xcrun simctl boot "$ID"; xcrun simctl bootstatus "$ID" -b > /dev/null
xcrun simctl install "$ID" ios/build/dd/Build/Products/Release-iphonesimulator/Poruch.app || exit 1
xcrun simctl privacy "$ID" grant microphone app.poruch.ios
SIMCTL_CHILD_PORUCH_TEST_CODE=test-code-1 xcrun simctl launch "$ID" app.poruch.ios || exit 1
sleep 20
v/bin/python core/tests/peer.py hostbuild/libporuch.dylib 127.0.0.1 test-code-1 - 20 & P=$!
sleep 10; xcrun simctl io "$ID" screenshot ios-shot1.png
wait $P; R=$?
xcrun simctl spawn "$ID" log show --last 2m --predicate 'process == "Poruch"' --style compact 2>/dev/null | tail -150 > ios-log.txt
cat ~/Library/Logs/DiagnosticReports/Poruch* 2>/dev/null | head -80
xcrun simctl spawn "$ID" launchctl list | grep -i poruch || exit 1
exit $R
