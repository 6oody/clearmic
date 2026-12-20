#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf -- "$work"' EXIT
for src in controller/call_ui_test.cpp tools/live_proof_test.cpp tests/continuity.cpp; do
    "${CXX:-g++}" -std=c++14 -Wall -Wextra -Werror -O2 "$src" -o "$work/test"
    "$work/test"
    printf 'PASS %s\n' "$src"
done
python3 tests/test_queue.py
python3 tools/live_proof_contract_test.py
if [[ $# -gt 0 ]]; then python3 tests/df_probe.py "$1"; fi
