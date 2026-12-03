#!/usr/bin/env bash
# Preset parity with arc.exe 0.67.1: for each -m level (and its x variant), the
# blocks of an archive holding one file per type must use the same method
# chains (ignoring dictionary sizes, which depend on the block size).
# Usage: preset_parity.sh <arc-ex> <Arc.exe> <wine> <arc.groups>
set -euo pipefail

arc_ex=$(realpath "$1")
oracle=$2
wine=$3
groups=$(realpath "$4")
export WINEDEBUG=-all

tmp=$(mktemp -d "${TMPDIR:-/tmp}/fa-preset.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
# arc-ex reads arc.groups from ~/.FreeArc first: a private HOME (for arc-ex
# only; wine keeps the real one) makes the test independent of what is
# installed on the machine.
home=$tmp/home
mkdir -p "$home/.FreeArc"
cp "$groups" "$home/.FreeArc/arc.groups"
# arc.exe reads arc.groups from its own directory: give it a private copy.
mkdir oracle
cp "$oracle" oracle/Arc.exe
cp "$groups" oracle/arc.groups
oracle=$tmp/oracle/Arc.exe

# One file per type FreeArc distinguishes. Contents are small but not trivial.
mkdir in
seq 1 20000 >in/text.txt                          # $text
head -c 60000 /dev/urandom >in/data.dat           # unmatched -> $default type
cp in/data.dat in/prog.exe                        # $exe
cp in/data.dat in/lib.obj                         # $obj
printf 'RIFF' >in/sound.wav; head -c 60000 /dev/zero >>in/sound.wav   # $wav
printf 'BM' >in/pic.bmp; head -c 60000 /dev/zero >>in/pic.bmp         # $bmp
cp in/data.dat in/song.mp3                        # $compressed

# Method chain per block, without numeric parameters (dictionary and memory
# sizes are limited to the block, which may differ by a few bytes).
methods() {
    tr -d '\r' | awk '/^---/{inside=!inside; next} inside{print $NF}' |
        sed -E 's/:[0-9]+(b|kb|mb|gb)?(:|\+|$)/\2/g; s/:[0-9]+(b|kb|mb|gb)?(:|\+|$)/\2/g' | sort
}

fail=0
for level in 0 1 2 3 4 5 6 7 8 9 1x 3x 5x 9x; do
    rm -f ours.arc theirs.arc
    (cd in && HOME=$home "$arc_ex" a ../ours.arc -m"$level" * >/dev/null)
    (cd in && "$wine" "$oracle" a ../theirs.arc -m"$level" * >/dev/null 2>&1)
    ours=$("$wine" "$oracle" lt ours.arc 2>/dev/null | methods)
    theirs=$("$wine" "$oracle" lt theirs.arc 2>/dev/null | methods)
    if [ "$ours" != "$theirs" ]; then
        echo "FAIL -m$level"
        echo "    arc.exe:"; echo "$theirs" | sed 's/^/      /'
        echo "    arc-ex:";  echo "$ours" | sed 's/^/      /'
        fail=1
    fi
done
[ "$fail" -eq 0 ] || exit 1
echo "preset parity OK"
