#!/usr/bin/env bash
# COMPAT #1: an update that fails halfway must leave the original archive
# intact (FreeArc 0.67 truncated it in place). The failure is forced with a
# file-size limit, so the write of the new archive dies with EFBIG partway.
# Also checks that a rewrite keeps the archive's permission bits and writes
# through a symlink instead of replacing the link.
# Usage: atomic_update.sh <arc-ex>
set -euo pipefail

arc_ex=$1

tmp=$(mktemp -d "${TMPDIR:-/tmp}/fa-atomic.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"

mkdir src
seq 1 20000 >src/small.txt
"$arc_ex" a old.arc src -m0 >/dev/null
sha_before=$(sha256sum old.arc | cut -d' ' -f1)

# 4 MiB of incompressible data, stored (-m0): the new archive cannot fit in
# the 1 MiB limit below.
head -c 4194304 /dev/urandom >src/big.bin

set +e
(
    trap '' XFSZ        # get EFBIG from write() instead of being killed
    ulimit -f 2048      # 1 MiB, in 512-byte blocks
    "$arc_ex" u old.arc src -m0 >out.txt 2>err.txt
)
code=$?
set -e

[ "$code" -ne 0 ] || { echo "FAIL: update past the size limit reported success"; exit 1; }
[ "$(sha256sum old.arc | cut -d' ' -f1)" = "$sha_before" ] ||
    { echo "FAIL: the original archive changed after a failed update"; exit 1; }
"$arc_ex" t old.arc >/dev/null || { echo "FAIL: the original archive no longer tests OK"; exit 1; }
leftover=$(find . -maxdepth 1 -name '*.fa-ex-*.tmp' | wc -l)
[ "$leftover" -eq 0 ] || { echo "FAIL: temporary file left behind"; ls -la; exit 1; }

# A successful update replaces the archive, keeping its permission bits
# (POSIX builds only: a Windows build under wine has no Unix modes to keep).
chmod 640 old.arc
"$arc_ex" u old.arc src -m0 >/dev/null
if [ -z "${FA_TARGET_WINDOWS:-}" ]; then
    [ "$(stat -c %a old.arc)" = "640" ] || { echo "FAIL: permissions not kept: $(stat -c %a old.arc)"; exit 1; }
fi
"$arc_ex" lb old.arc | tr -d '\r' | grep -qx 'src/big.bin' || { echo "FAIL: update did not add big.bin"; exit 1; }

# Updating through a symlink rewrites the target and keeps the link. Wine shows
# Unix symlinks as plain files, so a Windows build is checked on real Windows
# (mklink) instead.
if [ -n "${FA_TARGET_WINDOWS:-}" ]; then
    echo "atomic update OK (symlink case skipped under wine)"
    exit 0
fi
mv old.arc real.arc
ln -s real.arc link.arc
printf 'new file\n' >src/extra.txt
"$arc_ex" u link.arc src -m0 >/dev/null
[ -L link.arc ] || { echo "FAIL: the symlink was replaced by a regular file"; exit 1; }
"$arc_ex" lb real.arc | tr -d '\r' | grep -qx 'src/extra.txt' || { echo "FAIL: target not updated"; exit 1; }

echo "atomic update OK"
