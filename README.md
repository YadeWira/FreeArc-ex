# FreeArc-ex

**FreeArc-ex**: a maintained line of [FreeArc] 0.67.1, the `.arc` archiver by Bulat Ziganshin,
with the same format, the same command line and FreeArc's own codecs, lossless.

| Component | Status |
|---|---|
| Latest release | [![Release][relBadge]][relLink] |
| Reads and writes FreeArc 0.67.1 `.arc` | Yes, both directions, [checked against `arc.exe` 0.67.1][wCompat] |
| Linux x86_64, i686, ARM64 | Built and tested |
| Windows x64, x86 (Windows 7 SP1+) | Built and tested; x64 also on a real Windows 10 |
| GTK3 GUI | Linux only for now |

    arc-ex a backup.arc docs/        # -> backup.arc
    arc-ex x backup.arc              # -> docs/

FreeArc-ex is an archiver: one `.arc` holds many files, in solid blocks, with optional encryption
and a recovery record. Archives FreeArc 0.67.1 writes with the codecs and features FreeArc-ex
supports can be read (not yet: `lz4`, SFX, multi-volume), and what FreeArc-ex writes is listed, tested and extracted by the original `arc.exe`. Status: **0.1.0 pre-release**; use it on
copies of your files.

## What this line adds

- **Runs on current systems.** Five targets from one CMake build: Linux x86_64, i686 and ARM64,
  Windows x64 and x86. FreeArc 0.67 for Linux was i386 only.
- **No more half-written archives.** An update that fails or is cancelled (disk full, Ctrl+C)
  keeps the original `.arc` intact; 0.67 truncated it in place.
- **PPMd and GRZip on 64-bit.** 0.67's PPMd assumed 32-bit pointers and GRZip's LZP sized its
  table for them; FreeArc-ex emulates the 32-bit layout and fixes the table size, so the text
  methods of every preset work on every target and stay readable by `arc.exe`.
- **A native C++20 engine** instead of the Haskell one, with FreeArc's codecs kept byte for byte.
- **A GTK3 GUI** (`freearc-ex`): dual-pane file manager with drag and drop, create, update, test
  and extract with progress and cancel.

## Compatibility

The `.arc` format and the command line of FreeArc 0.67.1 are kept: archives interchange in both
directions, and **every `.arc` written with the codecs and container features FreeArc-ex supports,
by FreeArc 0.67.1 or any FreeArc-ex version, still opens**; `lz4`, SFX and multi-volume archives are
not read yet ([`docs/COMPAT.md`][compat]).
This is checked against the original `arc.exe` 0.67.1 under wine, not against our own
expectations: reading, writing, updating, solid blocks, encryption (`-p`, `-hp`) and the recovery
record. On a damaged archive, `t` reports which files fail their CRC, and `r` repairs it when it has
a recovery record (`-rr`). `lz4` is refused because the 2012 code rejects real blocks; the 1.10
decoder comes with the library update. Details: [Compatibility and format][wCompat].

## Install

Windows 7 SP1 or newer, 64-bit: download `FreeArc-ex-0.1.0-pre-setup.exe` from the
[release][relPre]. It installs `arc-ex.exe` and `arc.groups`, with an optional PATH entry. On Linux,
build from source (below). Details: [Installing][wInstall].

## Using arc-ex

| command | what it does |
|---|---|
| `a ARC [FILES...]` | add files to a new or existing archive |
| `u ARC [FILES...]` | add new files and replace changed ones |
| `f ARC [FILES...]` | replace changed files only |
| `d ARC NAMES...` | delete entries (names or wildcards) |
| `l ARC` / `lb ARC` | list contents / bare list of names |
| `t ARC` | test: decompress and check every file's CRC, write nothing |
| `x ARC [NAMES...]` | extract with paths |
| `r ARC [OUT]` | repair with the recovery record |
| `--version`, `--help` | version and usage |

`FILES` are names, folders (added whole) or masks with `*` and `?` (`-r` searches subfolders; no
`FILES` means `*`). Main options: `-m0`…`-m9` (presets, default `-m4`), `-mt` (the CPU count the
preset is chosen for), `-s` (solid blocks), `-p`/`-hp` (encryption), `-rr` (recovery record), `-dp`
(destination), `-o+`/`-o-` (overwrite policy), `-x` (exclude), `-cfg` (`arc.ini`). They mean what
they meant in `arc.exe` 0.67.1. Full reference: [Using arc-ex][wUsing].

## Benchmarks

Compressed size as % of the input, compression and extraction speed in MB/s. arc-ex at commit
`d7615bd` (GCC 14.2, Linux x64) and `arc.exe` 0.67.1 (under wine 10), same presets, on a 64-thread
Xeon E5-2697A v4 under load (about 27 of 64 threads busy), one run, 2026-12-02.

| set | preset | arc-ex size | comp | extract | arc.exe size | comp | extract |
|---|---|---|---|---|---|---|---|
| enwik8 (100 MB text) | `-m1` | 39.48% | 59.7 | 113.5 | 39.49% | 32.4 | 90.3 |
| | `-m2` | 26.58% | 16.6 | 8.7 | 26.83% | 34.7 | 46.9 |
| | `-m4` | 23.85% | 6.4 | 5.3 | 24.29% | 23.8 | 31.9 |
| | `-m5` | 23.02% | 3.3 | 3.1 | 23.02% | 2.8 | 3.7 |
| | `-m9` | 21.66% | 3.1 | 3.4 | 21.66% | 2.5 | 3.1 |
| mixed (55 files, 28 MB) | `-m1` | 45.45% | 49.9 | 98.3 | 45.48% | 25.0 | 40.6 |
| | `-m4` | 39.74% | 6.3 | 37.0 | 39.69% | 4.2 | 13.4 |
| | `-m9` | 38.80% | 2.3 | 15.4 | 38.78% | 2.7 | 12.1 |

Sizes are within 0.1% of `arc.exe` except text at `-m2`…`-m4` (about 1-2% smaller: GRZip gets
whole 8 MB blocks). On that text arc-ex is 2 to 6 times slower, because its codecs still run on one
thread while `arc.exe` uses every CPU. From `-m5` up, speeds on enwik8 are within 25% either way;
at `-m1`, and extracting the mixed set, arc-ex is faster (up to 3 times; part of `arc.exe`'s time
is wine's start-up). All levels, the sets and how to repeat it: [Benchmarks][wBench].

## Safety and robustness

| case | what happens |
|---|---|
| Update fails or is cancelled (disk full, Ctrl+C) | the original `.arc` is kept; the new one is written to a temporary file, flushed and renamed over it |
| Damaged data | `t` and `x` check each file's CRC-32 and name the failures |
| Damaged archive with `-rr` | `r` rebuilds damaged sectors from the recovery record |
| Wrong password | detected from the stored check code, before decrypting |
| Interrupted run | Ctrl+C or a termination signal removes the temporary; a crash, `kill -9` or power loss may leave `ARC.fa-ex-<pid>-<n>.tmp` next to the archive (the original is intact; delete the file) |

What it does **not** do: authenticate archives (encryption hides data, it does not sign it), or
repair an archive without a recovery record. Known 0.67 bugs still open (long paths on Windows,
dates outside 1970–2038, LZ4 CVE-2014-4611) are listed in [`docs/COMPAT.md`][compat]. Report a bug:
see the [FAQ][wFAQ]. Details: [Safety and robustness][wSafety].

## Building

CMake 3.25+ and a C++20 compiler (GCC 13+ or Clang 17+):

```sh
cmake -S . -B build/linux-x64 -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/linux-x64.cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build/linux-x64 -j
(cd build/linux-x64 && ctest --output-on-failure)
scripts/build-matrix.sh            # all five targets (mingw and qemu-user for the cross ones)
```

The GUI needs `libgtkmm-3.0-dev` and `-DFA_BUILD_GUI=ON`. Details: [Building][wBuild] and
[`docs/BUILD.md`][build].

## License

GPLv2, the same as FreeArc 0.67 (see [`LICENSE`](LICENSE)). The original FreeArc sources are kept
unmodified in `legacy/` as the reference.

[FreeArc]: https://sourceforge.net/projects/freearc/
[relBadge]: https://img.shields.io/github/v/release/YadeWira/FreeArc-ex?include_prereleases "Latest release"
[relLink]: https://github.com/YadeWira/FreeArc-ex/releases
[relPre]: https://github.com/YadeWira/FreeArc-ex/releases/tag/v0.1.0-pre
[compat]: docs/COMPAT.md
[build]: docs/BUILD.md
[wiki]: https://github.com/YadeWira/FreeArc-ex/wiki
[wInstall]: https://github.com/YadeWira/FreeArc-ex/wiki/Installing
[wUsing]: https://github.com/YadeWira/FreeArc-ex/wiki/Using-arc-ex
[wCompat]: https://github.com/YadeWira/FreeArc-ex/wiki/Compatibility-and-format
[wBench]: https://github.com/YadeWira/FreeArc-ex/wiki/Benchmarks
[wSafety]: https://github.com/YadeWira/FreeArc-ex/wiki/Safety-and-robustness
[wBuild]: https://github.com/YadeWira/FreeArc-ex/wiki/Building
[wFAQ]: https://github.com/YadeWira/FreeArc-ex/wiki/FAQ
