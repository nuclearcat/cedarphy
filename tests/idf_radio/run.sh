#!/bin/bash
# Build one configuration of the radio test and flash it.
#   tests/idf_radio/run.sh NAME PORT ROLE [cmake -D options...]
# Build output goes to build/radio/NAME. Needs an activated ESP-IDF.
set -e
here="$(cd "$(dirname "$0")" && pwd)"
name="$1"; port="$2"; role="$3"; shift 3
out="$here/../../build/radio/$name"
cd "$here"
idf.py -B "$out" -D SDKCONFIG="$out/sdkconfig" -D ROLE="$role" "$@" -p "$port" -b 1500000 flash
