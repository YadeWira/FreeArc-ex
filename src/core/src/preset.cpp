#include "fa/preset.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <thread>

namespace fa {
namespace {

std::string trim(const std::string& s)
{
    const auto begin = s.find_first_not_of(" \t\r\n");
    if (begin == std::string::npos) return {};
    const auto end = s.find_last_not_of(" \t\r\n");
    return s.substr(begin, end - begin + 1);
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::vector<std::string> split(const std::string& s, char sep)
{
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t end = s.find(sep, start);
        parts.push_back(s.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return parts;
}

// Glob match for the arc.groups patterns: '*' and '?' only, case-insensitive.
bool glob_match(std::string_view pattern, std::string_view text)
{
    std::size_t p = 0, t = 0, star = std::string::npos, mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' ||
                                   std::tolower(static_cast<unsigned char>(pattern[p])) ==
                                       std::tolower(static_cast<unsigned char>(text[t])))) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (star != std::string::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

std::string basename_of(const std::string& path)
{
    const std::size_t slash = path.find_last_of("/\\");
    return lower(slash == std::string::npos ? path : path.substr(slash + 1));
}

}  // namespace

// ---------------------------------------------------------------------------
// File classes (Cmdline.hs, "find_group"/"find_type").
//
// arc.groups is a list of headers ("$text", "$exe", ...) and masks. A mask
// belongs to the header above it; masks before any header belong to "$binary".
// The pseudo-header "$default" marks where unmatched files go: they take the
// type in force at that point (or the last header if there is no "$default").
// Whether a type gets its own compressor is decided later, against the method.

bool FileClasses::load(const std::filesystem::path& path, std::string& error)
{
    std::ifstream in(path);
    if (!in) {
        error = "cannot open groups file '" + path.string() + "'";
        return false;
    }
    masks_.clear();
    std::string type = "$binary";
    bool have_default = false;
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line[0] == ';') continue;
        std::replace(line.begin(), line.end(), '\\', '/');
        if (line[0] == '$') {
            const std::string header = lower(split(line, ' ')[0]);
            if (header == "$default") {
                default_type_ = type;
                default_index_ = masks_.size();
                have_default = true;
            } else {
                type = header;
            }
            continue;
        }
        masks_.push_back({lower(line), type});
    }
    if (!have_default) {
        default_type_ = type;
        default_index_ = masks_.size();
    }
    return true;
}

std::size_t FileClasses::group_index(const std::string& name) const
{
    const std::string base = basename_of(name);
    for (std::size_t i = 0; i < masks_.size(); ++i) {
        // Unmatched files sit where "$default" is: masks after it sort later.
        if (glob_match(masks_[i].pattern, base)) return i < default_index_ ? i : i + 1;
    }
    return default_index_;
}

std::string FileClasses::classify(const std::string& name, bool* matched) const
{
    const std::string base = basename_of(name);
    for (const auto& mask : masks_) {
        if (glob_match(mask.pattern, base)) {
            if (matched != nullptr) *matched = true;
            return mask.type;
        }
    }
    if (matched != nullptr) *matched = false;
    return default_type_;
}

// ---------------------------------------------------------------------------
// Method definitions (Compression.hs, "decode_method").

namespace {

// builtinMethodSubsts from FreeArc 0.67.1's Compression.hs, verbatim.
const char* const kBuiltin[] = {
    "x  = 9            ;highest compression mode using only internal algorithms",
    "ax = 9p           ;highest compression mode involving external compressors",
    "0  = storing",
    "1  = 1b",
    "1x = 1",
    "#  = #rep+exe+#xb / $obj=#b / $text=#t",
    "#x = #xb/#xt",
    "1t  = 1b",
    "2t  = grzip:m4:8m:32:h15                                             | ex2t",
    "3t  = dict:p: 64m:85% + lzp: 64m: 24:h20        :92% + grzip:m3:8m:l | ex3t",
    "4t  = dict:p: 64m:80% + lzp: 64m: 65:d1m:s16:h20:90% + ppmd:8:96m    | ex4t",
    "5t  = dict:p: 64m:80% + lzp: 80m:105:d1m:s32:h22:92% + ppmd:12:192m  | ex5t",
    "#t  = dict:p:128m:80% + lzp:160m:145:d1m:s32:h23:92% + ppmd:16:384m",
    "#b  = #rep+#bx",
    "1rep  = rep:  96m:256:c256",
    "2rep  = rep:  96m:256:c256",
    "3rep  = rep:  96m",
    "4rep  = rep:  96m",
    "5rep  = rep:  96m",
    "6rep  = rep: 256m",
    "7rep  = rep: 512m",
    "8rep  = rep:1024m",
    "9rep  = rep:2040m",
    "1xt = 1xb",
    "2xt = 2xb",
    "3xt = dict:  64m:80% + tor:7:96m:h64m",
    "4xt = dict:  64m:75% + 4binary",
    "#xt = dict: 128m:75% + #binary",
    "1xb = 1binary",
    "2xb = 2binary",
    "#xb = delta + #binary",
    "1binary = tor:4                       | ex1binary",
    "2binary = tor:6                       | ex2binary",
    "3binary = lzma: 96m:fast  :32:mc4     | ex3binary",
    "4binary = lzma: 96m:normal:16:mc8   | | ex4binary",
    "5binary = lzma: 96m:normal:32:mc32  | | ex5binary",
    "6binary = lzma: 32m:max",
    "7binary = lzma: 64m:max",
    "8binary = lzma:128m:max",
    "9binary = lzma:254m:max",
    "#d = #rep+exe+#xb / $obj=#b / $text=dict+#b / $compressed = #$compressed / $wav = #x$wav / $bmp = #x$bmp",
    "bcj = exe",
    "#bx = #xb",
    "#tx = #xt",
    "x#  = #x",
    "copy = storing",
    "exe2 = dispack",
    "dispack = dispack070",
    "wav     = tta      ;best compression",
    "wavfast = tta:m1   ;faster compression and decompression",
    "1$wav  = ;;; wavfast | bmpfastest",
    "2$wav  = wavfast",
    "#$wav  = wav",
    "#x$wav = wavfast",
    "bmp        = mm    + grzip:m1:l2048:a  ;best compression",
    "bmpfast    = mm    + grzip:m4:l:a      ;faster compression",
    "bmpfastest = mm:d1 + 1binary:t0        ;fastest one",
    "1$bmp  = ;;; bmpfastest",
    "2$bmp  = bmpfastest | bmpfast",
    "3$bmp  = bmpfast    | bmp",
    "#$bmp  = bmp",
    "1x$bmp = bmpfastest",
    "2x$bmp = bmpfastest",
    "#x$bmp = mm+#binary",
    "1$compressed   = storing | 1rep",
    "2$compressed   = 2rep + 1binary",
    "3$compressed   = 3rep + 1binary",
    "4$compressed   = 4rep + etor:c3",
    "#$compressed   = ",
    "1x$compressed  = storing | 1rep",
    "2x$compressed  = 2rep:8m + 1binary",
    "3x$compressed  = 3rep:8m + 1binary",
    "4x$compressed  = etor:8m:c3",
    "#x$compressed  = ",
    "xlz4   = 4x4:lz4",
    "elz4   = (|x)lz4",
    "lz4hc  = lz4:hc",
    "xlz4hc = 4x4:lz4:hc",
    "elz4hc = (|x)lz4hc",
    "xtor  = 4x4:tor",
    "xlzma = 4x4:lzma",
    "xppmd = 4x4:b7mb:ppmd",
    "etor  = (|x)tor",
    "elzma = (|x)lzma",
    "eppmd = (|x)ppmd",
    "ex1 = ex1b / $wav=mm:d1+ex1b:t0 / $bmp=mm:d1+ex1b:t0 / $compressed = #$compressed",
    "ex# = #rep+exe+ex#b / $obj=#rep+ex#b / $text=ex#t / $wav = #$wav / $bmp = #$bmp / $compressed = #$compressed",
    "#ex = ex#",
    "ex1b = ex1binary",
    "ex2b = ex2binary",
    "ex#b = delta + ex#binary",
    "ex1binary = xtor:3:8mb",
    "ex2binary = xtor:5",
    "ex3binary = xlzma:96mb:fast  :32:mc4",
    "ex4binary = xlzma:96mb:normal:16:mc8",
    "ex5binary = xlzma:96mb:normal:32:mc32",
    "ex6binary = 4x4:i0:lzma: 8mb:max",
    "ex7binary = 4x4:i0:lzma:16mb:max",
    "ex8binary = 4x4:i0:lzma:32mb:max",
    "ex9binary = 4x4:i0:lzma:64mb:max",
    "ex1t = ex1b",
    "ex2t = grzip:m4",
    "ex3t = grzip:m2",
    "ex4t = grzip:m1",
    "ex5t = dict:p: 64m:80% + lzp: 64m: 65:d1m:s32:h22:90% + xppmd:8:96m",
    "ex6t = dict:p: 64m:80% + lzp: 80m:105:d1m:s32:h22:92% + xppmd:12:192m",
    "ex#t = dict:p:128m:80% + lzp:160m:145:d1m:s32:h23:92% + xppmd:16:384m",
};

using Subst = std::pair<std::string, std::string>;

// split2: at the first `sep`; without it, the whole text and "".
Subst split2(const std::string& s, char sep)
{
    const std::size_t pos = s.find(sep);
    if (pos == std::string::npos) return {s, ""};
    return {s.substr(0, pos), s.substr(pos + 1)};
}

const std::string* find_subst(const std::vector<Subst>& list, const std::string& key)
{
    for (const auto& [k, v] : list) {
        if (k == key) return &v;
    }
    return nullptr;
}

}  // namespace

MethodTable::MethodTable()
{
    const unsigned hw = std::thread::hardware_concurrency();
    cpus_ = hw == 0 ? 1 : static_cast<int>(hw);
}

void MethodTable::set_cpus(int cpus)
{
    cpus_ = cpus < 1 ? 1 : cpus;
}

// select_by: "(A|B||D)" picks A for 1 cpu, B for 2-3, D for 4 or more (an empty
// alternative repeats the previous one); groups nest. The whole text is one
// implicit group.
std::string MethodTable::select_by_cpus(const std::string& text) const
{
    const std::string s = "(" + text + ")";
    // Innermost groups are resolved first: each '(' saves what came before it,
    // each ')' replaces the group with its chosen alternative.
    std::vector<std::string> stack;
    std::string acc;
    for (const char c : s) {
        if (c == '(') {
            stack.push_back(acc);
            acc.clear();
        } else if (c == ')' && !stack.empty()) {
            // Alternative cpus-1; an empty one repeats the previous, and past
            // the end the last one repeats.
            const auto alts = split(acc, '|');
            std::string last;
            const std::size_t n = std::min(alts.size(), static_cast<std::size_t>(cpus_));
            for (std::size_t k = 0; k < n; ++k) {
                if (!alts[k].empty()) last = alts[k];
            }
            acc = stack.back() + last;
            stack.pop_back();
        } else {
            acc += c;
        }
    }
    return acc;
}

// prepareSubsts: user definitions first, then the built-in ones; within each,
// lines without '#' before lines with '#'. Comments and all whitespace are
// removed, each '#' line becomes nine lines (digits 1..9), and every value has
// its cpu alternatives resolved. Lookups take the first match.
std::vector<std::pair<std::string, std::string>> MethodTable::prepared() const
{
    std::vector<std::string> builtin(std::begin(kBuiltin), std::end(kBuiltin));
    std::vector<Subst> list;
    const std::vector<std::string>* sources[] = {&user_lines_, &builtin};
    for (const auto* source : sources) {
        std::vector<std::string> ordered;
        for (const auto& line : *source) {
            if (line.find('#') == std::string::npos) ordered.push_back(line);
        }
        for (const auto& line : *source) {
            if (line.find('#') != std::string::npos) ordered.push_back(line);
        }
        for (const auto& raw : ordered) {
            std::string line = split2(raw, ';').first;
            line.erase(std::remove_if(line.begin(), line.end(),
                                      [](unsigned char c) { return std::isspace(c) != 0; }),
                       line.end());
            if (line.empty()) continue;
            if (line.find('#') != std::string::npos) {
                for (char d = '1'; d <= '9'; ++d) {
                    std::string expanded = line;
                    std::replace(expanded.begin(), expanded.end(), '#', d);
                    list.push_back(split2(expanded, '='));
                }
            } else {
                list.push_back(split2(line, '='));
            }
        }
    }
    for (auto& entry : list) entry.second = select_by_cpus(entry.second);
    return list;
}

// subst: expands the main method ("5" -> "5rep+exe+5xb/$obj=5b/$text=5t") and
// adds the per-group definitions that start with it ("5$wav=wav", ...).
static std::string subst(const std::vector<Subst>& list, const std::string& method, int depth)
{
    const auto parts = split(method, '/');
    const std::string& main = parts[0];
    std::string main_methods = main;
    if (depth < 32) {
        if (const std::string* value = find_subst(list, main)) {
            main_methods = subst(list, *value, depth + 1);
        }
    }
    std::vector<std::string> out{main_methods};
    // Group definitions: first definition of each name only.
    std::vector<std::string> seen;
    for (const auto& [k, v] : list) {
        if (std::find(seen.begin(), seen.end(), k) != seen.end()) continue;
        seen.push_back(k);
        const std::string joined = k + "=" + v;
        if (joined.size() > main.size() && joined.compare(0, main.size(), main) == 0 &&
            joined[main.size()] == '$') {
            out.push_back(joined.substr(main.size()));
        }
    }
    for (std::size_t i = 1; i < parts.size(); ++i) out.push_back(parts[i]);
    std::string result;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (i != 0) result += '/';
        result += out[i];
    }
    return result;
}

// subst2: expands every stage of a chain, keeping the stage's parameters
// ("xtor:3:8mb" -> "4x4:tor:3:8mb").
static std::string subst2(const std::vector<Subst>& list, const std::string& method, int depth)
{
    if (method.empty()) return {};
    std::string result;
    for (const auto& stage : split(method, '+')) {
        if (stage.empty()) continue;
        const std::size_t colon = stage.find(':');
        const std::string head = stage.substr(0, colon);
        const std::string params = colon == std::string::npos ? "" : stage.substr(colon);
        std::string expanded = stage;
        if (depth < 32) {
            if (const std::string* value = find_subst(list, head)) {
                expanded = subst2(list, *value + params, depth + 1);
            }
        }
        if (expanded.empty()) continue;
        if (!result.empty()) result += '+';
        result += expanded;
    }
    return result;
}

std::map<std::string, std::string> MethodTable::decode(const std::string& method) const
{
    const auto list = prepared();
    const std::string expanded = subst(list, select_by_cpus(trim(method)), 0);

    // split_to_methods: "m" | "m/$type=m2..." | "b/t/$type=m2..." (b/t means
    // exe+b by default, b for $obj and t for $text). Later entries win.
    const auto parts = split(expanded, '/');
    std::vector<Subst> methods;
    if (parts.size() == 1) {
        methods.push_back({"", expanded});
    } else if (!parts[1].empty() && parts[1][0] == '$') {
        methods.push_back({"", parts[0]});
        for (std::size_t i = 1; i < parts.size(); ++i) methods.push_back(split2(parts[i], '='));
    } else {
        methods.push_back({"", "exe+" + parts[0]});
        methods.push_back({"$obj", parts[0]});
        methods.push_back({"$text", parts[1]});
        for (std::size_t i = 2; i < parts.size(); ++i) methods.push_back(split2(parts[i], '='));
    }

    std::map<std::string, std::string> result;
    for (const auto& [type, chain] : methods) {
        const std::string resolved = subst2(list, select_by_cpus(chain), 0);
        if (resolved.empty()) {
            result.erase(type);  // "-m$bmp=" disables the special method for $bmp
        } else {
            result[type] = resolved;
        }
    }
    return result;
}

std::string MethodTable::resolve(const std::string& method, const std::string& file_type) const
{
    const auto decoded = decode(method);
    auto it = decoded.find(file_type);
    if (it == decoded.end()) it = decoded.find("");
    return it == decoded.end() ? std::string() : it->second;
}

bool MethodTable::load_ini(const std::filesystem::path& path, std::string& error)
{
    std::ifstream in(path);
    if (!in) {
        error = "cannot open '" + path.string() + "'";
        return false;
    }
    bool methods_section = false;
    std::string line;
    while (std::getline(in, line)) {
        const std::string trimmed = trim(line);
        if (trimmed.empty()) continue;
        if (trimmed[0] == '[') {
            methods_section = lower(trimmed) == "[compression methods]";
            continue;
        }
        if (methods_section) user_lines_.push_back(trimmed);
    }
    return true;
}

}  // namespace fa
