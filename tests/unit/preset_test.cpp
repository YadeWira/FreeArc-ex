#include <cstdio>
#include <string>

#include "fa/preset.h"

namespace {

int failures = 0;

void check(bool cond, const char* what)
{
    if (!cond) {
        std::printf("FAIL: %s\n", what);
        ++failures;
    } else {
        std::printf("ok: %s\n", what);
    }
}

}  // namespace

int main()
{
    // Expected values follow Compression.hs (builtinMethodSubsts/decode_method);
    // tests/integration/preset_parity.sh checks the same against arc.exe itself.
    fa::MethodTable one;
    one.set_cpus(1);
    fa::MethodTable four;
    four.set_cpus(4);

    check(one.resolve("0", "") == "storing", "preset 0 is storing");

    // "1 = 1b" wins over the generic "# = ..." line: no exe, tornado 4.
    check(one.resolve("1", "") == "rep:96m:256:c256+tor:4", "-m1, 1 cpu: rep+tor:4");
    check(four.resolve("1", "") == "rep:96m:256:c256+4x4:tor:3:8mb", "-m1, 4 cpus: rep+4x4:tor:3");

    // "#" line: default class gets exe, $obj does not, $text gets the text chain.
    const std::string d4 = one.resolve("4", "");
    check(d4 == "rep:96m+exe+delta+lzma:96m:normal:16:mc8", "-m4 default chain");
    check(one.resolve("4", "$obj") == "rep:96m+delta+lzma:96m:normal:16:mc8", "-m4 $obj chain");
    check(one.resolve("4", "$text").find("ppmd:8:96m") != std::string::npos,
          "-m4 text, 1 cpu: 4t (ppmd:8)");
    check(four.resolve("4", "$text") == "grzip:m1", "-m4 text, 4 cpus: ex4t (grzip:m1)");
    check(four.resolve("4", "").find("4x4:lzma:96mb:normal:16:mc8") != std::string::npos,
          "-m4, 4 cpus: multithreaded lzma");

    // Specific text levels are not overridden by "#t".
    check(one.resolve("2", "$text") == "grzip:m4:8m:32:h15", "-m2 text keeps 2t");

    // "b/t" form: exe+b by default, b for $obj, t for $text.
    const auto x5 = one.decode("5x");
    check(x5.at("") == "exe+delta+lzma:96m:normal:32:mc32", "-m5x default is exe+5xb");
    check(x5.at("$obj") == "delta+lzma:96m:normal:32:mc32", "-m5x $obj is 5xb");
    check(x5.at("$text") == "dict:128m:75%+lzma:96m:normal:32:mc32", "-m5x text is 5xt");

    // Per-group definitions: -m5 has $wav and $bmp, and no $compressed (empty).
    const auto m5 = one.decode("5");
    check(m5.count("$wav") == 1 && m5.at("$wav") == "tta", "-m5 $wav is tta");
    check(m5.count("$compressed") == 0, "-m5 has no $compressed chain");
    check(four.decode("1").at("$compressed") == "rep:96m:256:c256", "-m1, 4 cpus: $compressed is 1rep");

    // User overrides and raw methods.
    check(one.decode("4/$obj=2b").at("$obj") == "rep:96m:256:c256+tor:6", "-m4/$obj=2b");
    check(one.resolve("lzma:16mb", "") == "lzma:16mb", "raw method passes through");
    check(one.resolve("x", "") == one.resolve("9", ""), "-mx is -m9");
    check(one.resolve("x9", "") == one.resolve("9x", ""), "-mx9 is -m9x");

    // arc.groups types (Cmdline.hs): headers give the type, unmatched files the
    // type at "$default".
    fa::FileClasses classes;
    std::string error;
    if (!classes.load("data/arc.groups", error)) {
        std::printf("FAIL: cannot load data/arc.groups: %s\n", error.c_str());
        return 1;
    }
    check(classes.classify("src/a.txt") == "$text", ".txt is $text");
    check(classes.classify("prog.EXE") == "$exe", ".exe is $exe (case-insensitive)");
    check(classes.classify("lib.obj") == "$obj", ".obj is $obj");
    check(classes.classify("song.mp3") == "$compressed", ".mp3 is $compressed");
    bool matched = true;
    check(classes.classify("data.zzz", &matched) == "$binary" && !matched,
          "unmatched file takes the $default type");

    if (failures != 0) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("preset: all ok\n");
    return 0;
}
