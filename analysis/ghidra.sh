#!/bin/sh
# Import the reference ELF into a Ghidra project and decompile functions.
#
#   analysis/ghidra.sh import            create build/ghidra/ and analyse
#   analysis/ghidra.sh decomp [name...]  write build/ghidra/decomp/<name>.c
#                                        (all functions when no name given)
#
# Needs Ghidra (GHIDRA_HOME, default ~/opt/ghidra_12.2_PUBLIC) and a JDK it
# accepts. Run analysis/extract.py first. Everything written is analysis
# material under build/ and is not committed.
set -e
here=$(cd "$(dirname "$0")" && pwd)
repo=$(dirname "$here")
target=${TARGET:-esp32}
ghidra=${GHIDRA_HOME:-$HOME/opt/ghidra_12.2_PUBLIC}
proj="$repo/build/ghidra"
elf="$repo/build/ref/$target/libphy.elf"
headless="$ghidra/support/analyzeHeadless"
[ -x "$headless" ] || { echo "Ghidra not found at $ghidra; set GHIDRA_HOME" >&2; exit 1; }

cmd=$1
[ $# -gt 0 ] && shift
case "$cmd" in
import)
    [ -f "$elf" ] || { echo "run analysis/extract.py first" >&2; exit 1; }
    mkdir -p "$proj"
    "$headless" "$proj" cedarphy -import "$elf" -overwrite > "$proj/import.log" 2>&1
    grep -E 'Import succeeded|Analysis succeeded|Save succeeded' "$proj/import.log"
    ;;
decomp)
    "$headless" "$proj" cedarphy -process libphy.elf -noanalysis \
        -scriptPath "$here/ghidra" -postScript Decomp.java "$proj/decomp" "$@" \
        > "$proj/decomp.log" 2>&1
    grep -E 'decompiled|not found' "$proj/decomp.log"
    ;;
*)
    sed -n '2,10p' "$0"
    exit 1
    ;;
esac
