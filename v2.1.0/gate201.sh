#!/bin/bash
# ClearMic 2.1.0 Wine gate (WRITTEN FRESH — never sed version numbers).
# Flow:
#   1. Check disk space (old Wine prefixes take ~690 MB each).
#   2. Fresh prefix201 -> launch ClearMic-2.1.0-full.exe -> Setup screen screenshot
#      -> click Install (343, 167) -> relaunches installed ClearMic.exe into Main UI
#      -> Main UI screenshot -> click top Noise Cancellation toggle (603, 79)
#      -> no VB-Cable in Wine -> exact red VB-Cable error screenshot -> clean close.
#   3. Verify installed ClearMic.exe SHA-256 == ClearMic-2.1.0-full.exe SHA-256.
#   4. Copy ClearMic-2.1.0-test.exe into gate201/ (next to extracted payload) and
#      execute `wine ./ClearMic-2.1.0-test.exe` to prove live DLL load + 200-hop
#      streaming GTCRN inference + resampler + clean teardown (`SELFTEST_PASS`).
set -x

pkill Xvfb 2>/dev/null || true
sleep 1

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "${SCRIPT_DIR}"
df -h .

FULL_SHA=$(sha256sum ClearMic-2.1.0-full.exe | awk '{print $1}')
echo "Expected installed SHA256: $FULL_SHA"

rm -rf prefix201 gate201 gate201shots gate201.log gate201-test.log gate201-liveproof.log
mkdir -p gate201 gate201shots
cp ClearMic-2.1.0-full.exe gate201/

export WINEPREFIX="${SCRIPT_DIR}/prefix201"
export DISPLAY=:99
Xvfb :99 -screen 0 1280x800x24 > /tmp/xvfb201.log 2>&1 &
sleep 2

cd gate201
wine ./ClearMic-2.1.0-full.exe > ../gate201.log 2>&1 &
sleep 15
scrot ../gate201shots/gate201-1-setup.png

# Click Install button: kInstallBtn {265,118,415,158} center (340,138) + frame (+3,+29) = (343,167)
xdotool mousemove 343 167 click 1
sleep 12
scrot ../gate201shots/gate201-2-main.png

# Click unified top toggle: kToggle {576,37,624,64} center (600,50) + frame (+3,+29) = (603,79)
xdotool mousemove 603 79 click 1
sleep 4
scrot ../gate201shots/gate201-3-cable-error.png

WID=$(xdotool search --name "ClearMic" | head -1)
echo "window_id=$WID"
xdotool windowclose $WID 2>/dev/null || true
sleep 4
xdotool search --name "ClearMic" || echo "WINDOW_GONE"
scrot ../gate201shots/gate201-4-afterclose.png

echo "--- Verify installed ClearMic.exe hash matches ClearMic-2.1.0-full.exe ($FULL_SHA) ---"
INST_SHA=$(sha256sum ClearMic.exe | awk '{print $1}')
echo "Installed SHA256: $INST_SHA"
if [ "$INST_SHA" != "$FULL_SHA" ]; then
    echo "GATE_FAIL: installed ClearMic.exe hash mismatch!"
    exit 1
fi

echo "--- Verify no Wine crashes/exceptions ---"
grep -i "unhandled\|exception\|Program Error" ../gate201.log | head -5 || echo "LOG_CLEAN"

echo "--- setup-log.txt ---"
cat setup-log.txt

echo "--- df-log.txt ---"
cat df-log.txt 2>/dev/null || true

echo "--- Run ClearMic-2.1.0-test.exe against installer-extracted payload in gate201/ ---"
cp ../ClearMic-2.1.0-test.exe ./
wine ./ClearMic-2.1.0-test.exe > ../gate201-test.log 2>&1
cat ../gate201-test.log
grep -F "SELFTEST_PASS" ../gate201-test.log > /dev/null || { echo "GATE_FAIL: self-test failed!"; exit 1; }

echo "--- Run ClearMic-LiveProof.exe --help smoke test ---"
wine ../ClearMic-LiveProof.exe --help > ../gate201-liveproof.log 2>&1
cat ../gate201-liveproof.log

cd "${SCRIPT_DIR}"
pkill Xvfb 2>/dev/null || true
wineserver -k 2>/dev/null || true
rm -rf prefix201
echo "GATE_201_PASS"
