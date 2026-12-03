#!/bin/bash
# File arguments of a/u expand as in arc.exe 0.67.1 (FileInfo.hs): masks with
# * and ? over the folder of the argument, -r for subfolders, folders added
# whole, no arguments = "*". Expectations recorded from arc.exe under wine.
# Usage: wildcards.sh <arc-ex>   (FA_TARGET_WINDOWS=1: case-insensitive masks)
set -u
arc_ex=$1
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/t/sub/deep" "$tmp/t/Other"
cd "$tmp/t"
echo a >a.txt; echo b >B.TXT; echo c >c.dat; echo d >sub/d.txt; echo e >sub/e.dat
echo f >sub/deep/f.txt; echo g >Other/g.txt

fail=0
check() {  # check '<expected names>' <expected rc> args...
    local want=$1 want_rc=$2; shift 2
    rm -f ../w.arc
    "$arc_ex" a ../w.arc -m0 "$@" >/dev/null 2>&1
    local rc=$? got=""
    [ -f ../w.arc ] && got=$("$arc_ex" lb ../w.arc | tr -d '\r' | sort | tr '\n' ' ' | sed 's/ $//')
    if [ "$got" != "$want" ] || [ "$rc" != "$want_rc" ]; then
        echo "FAIL a $*: got rc=$rc [$got], want rc=$want_rc [$want]"
        fail=1
    fi
}

if [ -n "${FA_TARGET_WINDOWS:-}" ]; then both_txt='B.TXT a.txt'; upper_txt='B.TXT a.txt'
else both_txt='a.txt'; upper_txt='B.TXT'; fi
LC_ALL=C; export LC_ALL

check 'B.TXT a.txt c.dat' 0 '*'
check 'B.TXT a.txt c.dat' 0
check "$both_txt" 0 '*.txt'
check "$upper_txt" 0 '*.TXT'
check "$(printf '%s\n' $both_txt Other/g.txt sub/deep/f.txt sub/d.txt | sort | tr '\n' ' ' | sed 's/ $//')" 0 -r '*.txt'
check 'sub/d.txt' 0 'sub/*.txt'
check 'sub/d.txt sub/deep/f.txt' 0 -r 'sub/*.txt'
check 'sub sub/d.txt sub/deep sub/deep/f.txt sub/e.dat' 0 sub
check 'sub sub/d.txt sub/deep sub/deep/f.txt sub/e.dat' 0 sub/
check 'a.txt' 0 'a?txt'
check 'B.TXT Other Other/g.txt a.txt c.dat sub sub/d.txt sub/deep sub/deep/f.txt sub/e.dat' 0 -r '*'
check '' 1 'nonexist*'
check '' 1 'su*'
check 'sub/d.txt' 0 -r d.txt
check 'sub sub/d.txt sub/deep sub/deep/f.txt sub/e.dat' 0 -r f.txt sub
check 'a.txt' 0 a.txt 'a*'
check 'c.dat sub sub/d.txt sub/deep sub/deep/f.txt sub/e.dat' 0 -r '*.dat' sub

# A plain name that does not exist is still an error (arc.exe skips it).
rm -f ../w.arc
if "$arc_ex" a ../w.arc -m0 a.txt missing.txt >/dev/null 2>&1; then
    echo "FAIL: a missing file was accepted"; fail=1
fi

# u takes masks too.
"$arc_ex" a ../w.arc -m0 a.txt >/dev/null 2>&1
"$arc_ex" u ../w.arc -m0 '*.dat' >/dev/null 2>&1
got=$("$arc_ex" lb ../w.arc | tr -d '\r' | sort | tr '\n' ' ' | sed 's/ $//')
[ "$got" = "a.txt c.dat" ] || { echo "FAIL u '*.dat': [$got]"; fail=1; }

[ "$fail" -eq 0 ] || exit 1
echo "wildcards OK"
