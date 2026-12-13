#!/bin/bash
set -euo pipefail
# $1 is a prepared upstream tree, $2 a host LVGL 9.2.2 build with lv.a and fonts.
tests="$(cd "$(dirname "$0")" && pwd)"
board="$1/main/boards/coolkit-xz-02"
host="$2"
scratch="$(mktemp -d)"
trap 'rm -rf "$scratch"' EXIT
python3 "$tests/idle.py" "$1" "$host"
flags=(-I"$host" -I"$host/lvgl" -I"$board" -I"$host/fonts/include" -DLV_CONF_INCLUDE_SIMPLE)
"${CC:-cc}" -std=gnu11 "${flags[@]}" -c "$board/clock_digits.c" -o "$scratch/digits.o"
"${CXX:-c++}" -std=c++17 "${flags[@]}" "$tests/aqi.cc" "$board/forest_clock.cc" "$scratch/digits.o" "$host/lv.a" -o "$scratch/aqi"
"$scratch/aqi" "$board/forest_clock.bin"
