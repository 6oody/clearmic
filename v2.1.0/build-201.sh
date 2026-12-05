#!/bin/bash
# ClearMic 2.1.0 build — full + slim + self-test. Written fresh (never sed
# version numbers). NEVER pipe windres or g++ output through head/tail
# (SIGPIPE truncates embedded RCDATA mid-write); redirect to log files and
# inspect them after completion.
#
# Supports two modes:
#   Default (CM_LEGACY_DF=0): Item 1 + Item 2 + Item 3 (GTCRN via sherpa-onnx C API)
#   Contingency (CM_LEGACY_DF=1): Item 1 + Item 2 with v2.0.0 DeepFilterNet model
#     if sherpa-onnx fails any gate on the VM before the Nov 19 bridge deadline.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "${SCRIPT_DIR}/controller"

MODE_FLAGS=""
INC_FLAGS="-Iort-include"

if [ "${CM_LEGACY_DF:-0}" = "1" ]; then
    echo "=== MODE: ClearMic 2.1.0 CONTINGENCY (CM_LEGACY_DF=1: Items 1+2 + DeepFilterNet) ==="
    MODE_FLAGS="-DCM_LEGACY_DF=1"
    test -s payload_full/denoiser_model.onnx
    test -s payload_full/onnxruntime.dll
    S_MOD=$(stat -c%s payload_full/denoiser_model.onnx)
    S_ORT=$(stat -c%s payload_full/onnxruntime.dll)
    cat > clearmic.rc <<EOF
// ClearMic v2.1.0 resources (contingency DF mode).
#include <windows.h>

1 ICON "clearmic.ico"

203 RCDATA "payload_full/denoiser_model.onnx"
218 RCDATA "payload_full/onnxruntime.dll"
EOF
    cat > payload_table.inc <<EOF
// GENERATED — do not edit by hand.
static const PayloadItem kPayload[] = {
    {203, L"denoiser_model.onnx", ${S_MOD}},
    {218, L"onnxruntime.dll", ${S_ORT}},
};
EOF
else
    echo "=== MODE: ClearMic 2.1.0 PRIMARY (Items 1+2+3: GTCRN via sherpa-onnx C API) ==="
    INC_FLAGS="-Iort-include -Isherpa-include"
    test -f sherpa-include/sherpa-onnx/c-api/c-api.h
    test -s payload_full/gtcrn_simple.onnx
    test -s payload_full/onnxruntime.dll
    test -s payload_full/sherpa-onnx-c-api.dll

    echo "=== Inspecting sherpa-onnx-c-api.dll PE imports ==="
    x86_64-w64-mingw32-objdump -p payload_full/sherpa-onnx-c-api.dll | grep "DLL Name:" || true

    echo "=== Syncing clearmic.rc + payload_table.inc byte-exact from payload_full/ ==="
    S_GTCRN=$(stat -c%s payload_full/gtcrn_simple.onnx)
    S_ORT=$(stat -c%s payload_full/onnxruntime.dll)
    S_SHERPA=$(stat -c%s payload_full/sherpa-onnx-c-api.dll)

    cat > clearmic.rc <<EOF
// ClearMic v2.1.0 resources: icon + GTCRN/sherpa-onnx payload.
#include <windows.h>

1 ICON "clearmic.ico"

203 RCDATA "payload_full/gtcrn_simple.onnx"
218 RCDATA "payload_full/onnxruntime.dll"
219 RCDATA "payload_full/sherpa-onnx-c-api.dll"
EOF
    cat > payload_table.inc <<EOF
// GENERATED — do not edit by hand.
static const PayloadItem kPayload[] = {
    {203, L"gtcrn_simple.onnx", ${S_GTCRN}},
    {218, L"onnxruntime.dll", ${S_ORT}},
    {219, L"sherpa-onnx-c-api.dll", ${S_SHERPA}},
};
EOF

    # If the extracted sherpa-onnx lib/ dir shipped any extra non-system sibling DLLs
    # (e.g. sherpa-onnx-core.dll / kaldi-native-fbank-core.dll), embed them too (IDs 220+).
    NEXT_ID=220
    for extra in payload_full/*.dll; do
        base=$(basename "$extra")
        case "$base" in
            onnxruntime.dll|sherpa-onnx-c-api.dll|Sonar.*|DirectML.dll|DnnProcessor.dll) continue ;;
        esac
        sz=$(stat -c%s "$extra")
        echo "${NEXT_ID} RCDATA \"payload_full/${base}\"" >> clearmic.rc
        sed -i "/^};$/i \\    {${NEXT_ID}, L\"${base}\", ${sz}}," payload_table.inc
        NEXT_ID=$((NEXT_ID + 1))
    done
fi

cat clearmic.rc
cat payload_table.inc

echo "=== windres full + slim (redirected to logs, never piped) ==="
rm -f clearmic.o clearmic_slim.o ../build-201-*.log
x86_64-w64-mingw32-windres -O coff clearmic.rc -o clearmic.o > ../build-201-windres-full.log 2>&1
cat ../build-201-windres-full.log
x86_64-w64-mingw32-windres -O coff clearmic_slim.rc -o clearmic_slim.o > ../build-201-windres-slim.log 2>&1
cat ../build-201-windres-slim.log
ls -lh clearmic.o clearmic_slim.o

# Compiler flags: default gnu++ dialect — NEVER add -std=c++17 (breaks _stdcall in ORT header)
# and NEVER add -mavx2 / -mfma (target CPU is Intel i5-3570 Ivy Bridge: SSE4.1/AVX1 only).
CXXFLAGS="-O2 -s -municode -static -finput-charset=UTF-8 -fwide-exec-charset=UTF-16LE ${MODE_FLAGS} ${INC_FLAGS}"
LIBS="-lole32 -loleaut32 -lshell32 -luuid -lwinhttp -lbcrypt -lavrt"

echo "=== g++ full ==="
x86_64-w64-mingw32-g++ ${CXXFLAGS} -mwindows -o ../ClearMic-2.1.0-full.exe clearmic.cpp engine2.cpp clearmic.o ${LIBS} > ../build-201-gpp-full.log 2>&1
cat ../build-201-gpp-full.log

echo "=== g++ slim ==="
x86_64-w64-mingw32-g++ ${CXXFLAGS} -mwindows -o ../ClearMic-2.1.0-slim.exe clearmic.cpp engine2.cpp clearmic_slim.o ${LIBS} > ../build-201-gpp-slim.log 2>&1
cat ../build-201-gpp-slim.log

echo "=== g++ self-test ==="
x86_64-w64-mingw32-g++ ${CXXFLAGS} -mconsole -o ../ClearMic-2.1.0-test.exe clearmic_test.cpp engine2.cpp ${LIBS} > ../build-201-gpp-test.log 2>&1
cat ../build-201-gpp-test.log

echo "=== g++ live proof tool ==="
x86_64-w64-mingw32-g++ -O2 -s -municode -static -finput-charset=UTF-8 -fwide-exec-charset=UTF-16LE -mconsole -o ../ClearMic-LiveProof.exe ../tools/live_proof.cpp -lole32 -loleaut32 -luuid -lavrt > ../build-201-gpp-liveproof.log 2>&1
cat ../build-201-gpp-liveproof.log

echo "=== verify sizes & hashes ==="
ls -lh ../ClearMic-*.exe
sha256sum ../ClearMic-*.exe

echo "=== gate A: zero static onnx/sherpa PE imports ==="
if x86_64-w64-mingw32-objdump -p ../ClearMic-2.1.0-full.exe ../ClearMic-2.1.0-slim.exe ../ClearMic-2.1.0-test.exe ../ClearMic-LiveProof.exe | grep -iE "DLL Name:.*(onnx|sherpa)"; then
    echo "FAIL: static onnx/sherpa import detected!"
    exit 1
fi
echo "PASS: zero static onnx/sherpa imports across all 4 exes"

echo "=== gate B: zero AVX2/FMA instructions in ClearMic binaries (+ sherpa DLL check) ==="
AVX2_PAT='vfmadd|vfmsub|vfnmadd|vfnmsub|vperm2i128|vbroadcasti128|vinserti128|vextracti128|vpgather|vgathers|shlx|shrx|sarx|mulx|rorx'
for bin in ../ClearMic-2.1.0-full.exe ../ClearMic-2.1.0-slim.exe ../ClearMic-2.1.0-test.exe ../ClearMic-LiveProof.exe; do
    base=$(basename "$bin")
    if x86_64-w64-mingw32-objdump -d "$bin" | grep -E "${AVX2_PAT}" > "../build-201-avx2-${base}.log"; then
        echo "FAIL: AVX2/FMA/BMI2 instruction found in ${base}!"
        cat "../build-201-avx2-${base}.log"
        exit 1
    fi
    echo "PASS: ${base} is 100% free of AVX2/FMA/BMI2"
done

if [ "${CM_LEGACY_DF:-0}" != "1" ]; then
    if x86_64-w64-mingw32-objdump -d payload_full/sherpa-onnx-c-api.dll | grep -E "${AVX2_PAT}" > ../build-201-avx2-sherpa.log; then
        echo "WARNING: AVX2/FMA mnemonics detected in sherpa-onnx-c-api.dll — inspect ../build-201-avx2-sherpa.log to verify CPUID dispatch vs unguarded /arch:AVX2! If unguarded, rebuild with CM_LEGACY_DF=1 or older SSE2 sherpa release."
        exit 1
    fi
    echo "PASS: sherpa-onnx-c-api.dll is free of unguarded AVX2/FMA/BMI2"
fi

echo "=== gate C: zero leftover Sonar / C:-write / IPolicyConfig references ==="
if grep -rn -iE "sonar|steelseries|agssetup|apoapi|ipolicyconfig|setdefaultendpoint|gettemppath|csidl_program_files" clearmic.cpp engine2.h engine2.cpp sherpa_loader.h clearmic_test.cpp clearmic.rc payload_table.inc ../tools/live_proof.cpp ../tools/upgrade-vbcable-b1-noreboot.ps1; then
    echo "FAIL: forbidden legacy/C:/default-switch reference in source!"
    exit 1
fi
if strings ../ClearMic-2.1.0-slim.exe | grep -iE "sonar|steelseries|agssetup|apoapi"; then
    echo "FAIL: ASCII legacy string found in slim binary!"
    exit 1
fi
if strings -el ../ClearMic-2.1.0-slim.exe | grep -iE "sonar|steelseries|agssetup|apoapi|2\.0\.0"; then
    echo "FAIL: UTF-16LE legacy or stale version string found in slim binary!"
    exit 1
fi
strings -el ../ClearMic-2.1.0-full.exe | grep -F "2.1.0" > /dev/null || { echo "FAIL: version 2.1.0 missing in binary!"; exit 1; }
echo "PASS: source & binary string audits clean (2.1.0 confirmed)"

echo "BUILD_201_OK"
