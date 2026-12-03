#include <algorithm>
#include <cctype>
#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "fa/arc.h"
#include "fa/arc_writer.h"
#include "fa/atomic_file.h"
#include "fa/crc32.h"
#include "fa/format.h"
#include "fa/preset.h"
#include "fa/method.h"
#include "fa/update.h"
#include "fa/crypto.h"
#include "fa/repair.h"
#include "fa/ops.h"
#include "fa/lua.h"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

// An interrupted run must not leave the archive's temporary file behind. The
// archive itself is safe either way: it is only replaced once fully written.
#ifdef _WIN32
BOOL WINAPI on_console_event(DWORD)
{
    fa::remove_pending_temp_files();
    return FALSE;  // let the default handler end the process as before
}
#else
extern "C" void on_signal(int sig)
{
    fa::remove_pending_temp_files();
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}
#endif

// The program's own directory.
std::filesystem::path exe_dir()
{
#ifdef _WIN32
    wchar_t buf[32768];
    const DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    if (n == 0 || n >= std::size(buf)) return {};
    return std::filesystem::path(std::wstring(buf, n)).parent_path();
#else
    std::error_code ec;
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
    return ec ? std::filesystem::path() : exe.parent_path();
#endif
}

// Folders FreeArc reads arc.groups and arc*.ini from (Files.hs,
// configFilePlaces): the personal folder first (%APPDATA%\FreeArc on Windows,
// ~/.FreeArc elsewhere), then the program's folder on Windows or /etc/FreeArc
// on Unix. On Unix the program's folder is also searched, last, so a binary
// built from source finds the arc.groups copied next to it.
std::vector<std::filesystem::path> config_dirs()
{
    std::vector<std::filesystem::path> dirs;
#ifdef _WIN32
    if (const wchar_t* appdata = _wgetenv(L"APPDATA"); appdata != nullptr && *appdata != 0) {
        dirs.push_back(std::filesystem::path(appdata) / "FreeArc");
    }
    if (auto dir = exe_dir(); !dir.empty()) dirs.push_back(dir);
#else
    if (const char* home = std::getenv("HOME"); home != nullptr && *home != 0) {
        dirs.push_back(std::filesystem::path(home) / ".FreeArc");
    }
    dirs.push_back("/etc/FreeArc");
    if (auto dir = exe_dir(); !dir.empty()) dirs.push_back(dir);
#endif
    return dirs;
}

std::vector<std::filesystem::path> config_places(const std::string& name)
{
    std::vector<std::filesystem::path> places;
    for (const auto& dir : config_dirs()) places.push_back(dir / name);
    return places;
}

// Case-insensitive '*'/'?' match, for "arc*.ini".
bool name_matches(std::string_view pattern, std::string_view text)
{
    std::size_t p = 0, t = 0, star = std::string_view::npos, mark = 0;
    auto low = [](char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); };
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || low(pattern[p]) == low(text[t]))) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

// findFiles: a spec with a directory is used as is; otherwise every file
// matching it in each config folder, a name found earlier hiding later ones.
std::vector<std::filesystem::path> find_config_files(const std::string& spec)
{
    const std::filesystem::path given(spec);
    if (given.has_parent_path()) return {given};
    std::vector<std::filesystem::path> found;
    std::vector<std::string> seen;
    for (const auto& dir : config_dirs()) {
        std::error_code ec;
        std::vector<std::filesystem::path> here;
        for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
            const std::string name = entry.path().filename().string();
            if (entry.is_regular_file(ec) && name_matches(spec, name)) here.push_back(entry.path());
        }
        std::sort(here.begin(), here.end());
        for (const auto& path : here) {
            std::string key = path.filename().string();
            std::transform(key.begin(), key.end(), key.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
            seen.push_back(key);
            found.push_back(path);
        }
    }
    return found;
}

// The value of -mt: digits, or "", "=", "+", "-", "--" (Cmdline.hs).
bool is_threads_option(std::string_view n)
{
    if (!n.empty() && n[0] == '=') n.remove_prefix(1);
    if (n.empty() || n == "+" || n == "-" || n == "--") return true;
    for (const char c : n) {
        if (c < '0' || c > '9') return false;
    }
    return true;
}

void install_interrupt_cleanup()
{
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console_event, TRUE);
#else
    for (int sig : {SIGINT, SIGTERM, SIGHUP}) std::signal(sig, on_signal);
#endif
}

// FreeArc's -s grammar: "" = all together, "-" = one file per block, "e" = by
// extension, "100f" = 100 files, "10m"/"1mb" = by size. Tokens concatenate.
bool parse_solid(const std::string& text, std::vector<fa::SolidRule>& rules, std::string& error)
{
    if (text.empty()) {
        rules.push_back(fa::SolidRule{});
        return true;
    }
    if (text == "-") {
        rules.push_back({fa::SolidRule::Kind::None, 0});
        return true;
    }
    rules.clear();
    std::size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if (c == 'e') {
            rules.push_back({fa::SolidRule::Kind::Ext, 0});
            ++i;
            continue;
        }
        if (!std::isdigit(static_cast<unsigned char>(c))) {
            error = "bad solid option '-s" + text + "'";
            return false;
        }
        std::size_t start = i;
        while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) ++i;
        const std::string number = text.substr(start, i - start);
        std::string suffix;
        while (i < text.size() && std::isalpha(static_cast<unsigned char>(text[i]))) {
            suffix.push_back(static_cast<char>(std::tolower(text[i])));
            ++i;
        }
        if (suffix.empty() || suffix == "f") {
            rules.push_back({fa::SolidRule::Kind::Files,
                             static_cast<std::uint64_t>(std::strtoull(number.c_str(), nullptr, 10))});
        } else {
            const std::uint64_t size = fa::parse_mem(number + suffix);
            if (size == 0) {
                error = "bad solid option '-s" + text + "'";
                return false;
            }
            rules.push_back({fa::SolidRule::Kind::Size, size});
        }
    }
    return true;
}

// FreeArc's exit codes (legacy/haskell/Errors.hs).
constexpr int kExitSuccess = 0;
constexpr int kExitWarnings = 1;
constexpr int kExitFatal = 2;
constexpr int kExitBadPassword = 21;

bool glob_match(const std::string& pattern, const std::string& text)
{
    std::size_t p = 0, t = 0, star = std::string::npos, mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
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
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool matches_any(const std::vector<std::string>& masks, const std::string& name)
{
    for (const auto& mask : masks) {
        if (glob_match(mask, name) || glob_match(mask, basename_of(name))) return true;
    }
    return false;
}

// FreeArc's mask match (Utils.hs, compile_RE): '*' any run, '?' one char;
// case-insensitive on Windows only (Files.hs, filenameLower).
template <typename Char>
bool mask_match(const std::basic_string<Char>& pattern, const std::basic_string<Char>& text)
{
    std::size_t p = 0, t = 0, star = std::basic_string<Char>::npos, mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == Char('?') || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == Char('*')) {
            star = p++;
            mark = t;
        } else if (star != std::basic_string<Char>::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == Char('*')) ++p;
    return p == pattern.size();
}

bool name_matches_mask(const std::filesystem::path& mask, const std::filesystem::path& name)
{
#ifdef _WIN32
    auto lower = [](std::wstring s) {
        std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return std::towlower(c); });
        return s;
    };
    return mask_match(lower(mask.wstring()), lower(name.wstring()));
#else
    return mask_match(mask.native(), name.native());
#endif
}

bool has_wildcards(const std::string& spec)
{
    return spec.find_first_of("*?") != std::string::npos;
}

// Expands the file arguments of a/u/f the way FreeArc does (FileInfo.hs,
// find_filter_and_process_files): a directory is added whole; otherwise the
// last component is a mask over the files of its (literal) directory, searched
// in subdirectories too with -r. "*" alone adds only the files of the folder,
// or everything (folders included) with -r. A plain name without -r is passed
// on as given, so a missing file is still an error.
std::vector<std::filesystem::path> expand_filespecs(const std::vector<std::string>& specs,
                                                    bool recursive)
{
    namespace fs = std::filesystem;
    std::vector<fs::path> out;
    for (const auto& spec : specs) {
        std::error_code ec;
        const bool trailing_slash = !spec.empty() && (spec.back() == '/' || spec.back() == '\\');
        fs::path path(spec);
        if (trailing_slash || fs::is_directory(path, ec)) {
            std::string dir = spec;
            while (dir.size() > 1 && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
            out.emplace_back(dir);
            continue;
        }
        if (!has_wildcards(spec) && !recursive) {
            out.push_back(path);
            continue;
        }
        const fs::path dir = path.parent_path();
        const fs::path mask = path.filename();
        const fs::path root = dir.empty() ? fs::path(".") : dir;
        const bool everything = mask == fs::path("*");
        std::vector<fs::path> found;
        // Walk `root` (and, with -r, its subfolders) in name order.
        std::vector<fs::path> pending{fs::path()};
        while (!pending.empty()) {
            const fs::path rel = pending.back();
            pending.pop_back();
            std::vector<fs::directory_entry> children;
            for (const auto& child : fs::directory_iterator(root / rel, ec)) children.push_back(child);
            if (ec) continue;
            std::sort(children.begin(), children.end());
            std::vector<fs::path> subdirs;
            for (const auto& child : children) {
                std::error_code cec;
                const fs::path name = child.path().filename();
                const fs::path item = dir.empty() ? rel / name : dir / rel / name;
                if (child.is_directory(cec)) {
                    if (everything && recursive) {
                        found.push_back(item);  // added whole, folder entry included
                    } else if (recursive && !child.is_symlink(cec)) {
                        subdirs.push_back(rel / name);
                    }
                } else if (child.is_regular_file(cec) &&
                           (everything || name_matches_mask(mask, name))) {
                    found.push_back(item);
                }
            }
            for (auto it = subdirs.rbegin(); it != subdirs.rend(); ++it) pending.push_back(*it);
        }
        out.insert(out.end(), found.begin(), found.end());
    }

    // Each file once: drop repeats and files inside a folder that is added whole.
    std::vector<fs::path> unique;
    std::vector<std::string> seen;
    std::vector<std::string> whole_dirs;
    for (const auto& p : out) {
        std::error_code ec;
        if (fs::is_directory(p, ec)) whole_dirs.push_back(p.lexically_normal().generic_string());
    }
    for (const auto& p : out) {
        const std::string key = p.lexically_normal().generic_string();
        if (std::find(seen.begin(), seen.end(), key) != seen.end()) continue;
        bool inside = false;
        for (const auto& d : whole_dirs) {
            if (key.size() > d.size() && key.compare(0, d.size(), d) == 0 && key[d.size()] == '/') {
                inside = true;
                break;
            }
        }
        if (inside) continue;
        seen.push_back(key);
        unique.push_back(p);
    }
    return unique;
}

constexpr const char* kProgram = "FreeArc-ex";
constexpr const char* kVersion = "0.1.0";
constexpr const char* kCompatibleWith = "FreeArc 0.67.1";

void print_version()
{
    std::printf("%s %s (compatible with %s) — pre-release\n", kProgram, kVersion,
                kCompatibleWith);
}

void print_usage(std::FILE* out)
{
    std::fprintf(out,
                 "%s %s - extended support for %s archives\n"
                 "\n"
                 "Usage: arc-ex command [options...] archive [files...]\n"
                 "\n"
                 "Commands (M1):\n"
                 "  a        add files to a new archive\n"
                 "  u        add new files and replace changed ones\n"
                 "  f        replace changed files (no new entries)\n"
                 "  d        delete entries (name or wildcard)\n"
                 "  r        repair a damaged archive using its recovery record\n"
                 "             [output]  default: fixed.<archive>\n"
                 "             -mMETHOD   compression: 0/storing or lzma[:DICT]\n"
                 "  l        list archive contents\n"
                 "  lb       bare list of file names\n"
                 "  t        test archive integrity (per-file CRCs)\n"
                 "  x        extract archive\n"
                 "             -dpDIR   extract into DIR (default: current directory)\n"
                 "\n"
                 "Files for a/u/f: names, folders (added whole) or masks with * and ?\n"
                 "(default: *); -r also searches subfolders.\n"
                 "\n"
                 "General options:\n"
                 "  -h, --help       show this help\n"
                 "  -V, --version    show the version\n"
                 "\n"
                 "Limits: `storing` and a single `lzma` stage only, so far.\n",
                 kProgram, kVersion, kCompatibleWith);
}

std::string format_time(std::int32_t seconds)
{
    if (seconds == 0) return "-";
    const std::time_t t = static_cast<std::time_t>(seconds);
    std::tm tm{};
#if defined(_WIN32)
    // MinGW has no localtime_r; the CLI is single-threaded.
    if (localtime_s(&tm, &t) != 0) return "-";
#else
    if (localtime_r(&t, &tm) == nullptr) return "-";
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M", &tm);
    return buf;
}

std::string format_size(std::uint64_t size)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(size));
    return buf;
}

int list_archive(const fa::ArchiveInfo& info)
{
    std::printf("%12s  %-16s  %s\n", "size", "date", "name");
    std::printf("%s\n", "------------------------------------------------------------");
    std::uint64_t total = 0;
    std::size_t entries = 0;
    for (const auto& file : info.files) {
        std::printf("%12s  %-16s  %s%s\n", format_size(file.size).c_str(),
                    format_time(file.mtime).c_str(), file.name.c_str(), file.is_dir ? "/" : "");
        if (!file.is_dir) {
            total += file.size;
            ++entries;
        }
    }
    std::printf("%s\n", "------------------------------------------------------------");
    std::printf("%zu file(s), %llu byte(s)\n", entries,
                static_cast<unsigned long long>(total));
    if (info.locked) std::printf("archive is locked\n");
    return 0;
}

// Walks the data blocks, checking (and optionally writing) every file.
int process_archive(const fa::Archive& archive, const std::string& output_dir, bool extract,
                    const std::vector<std::string>& masks, const std::vector<std::string>& excludes,
                    bool overwrite)
{
    const fa::ArchiveInfo& info = archive.info();
    std::size_t failures = 0;
    std::uint64_t written = 0;

    for (std::size_t b = 0; b < info.data_blocks.size(); ++b) {
        std::vector<std::uint8_t> data;
        std::string error;
        if (!archive.read_data_block(b, data, error)) {
            std::fprintf(stderr, "arc-ex: block %zu: %s\n", b, error.c_str());
            if (error.find("password") != std::string::npos) return kExitBadPassword;
            ++failures;
            continue;
        }

        const fa::DataBlock& block = info.data_blocks[b];
        for (std::size_t i = 0; i < block.file_count; ++i) {
            const fa::FileEntry& file = info.files[block.first_file + i];
            if (extract && !file.is_dir) {
                if (!masks.empty() && !matches_any(masks, file.name)) continue;
                if (!excludes.empty() && matches_any(excludes, file.name)) continue;
            }
            if (file.is_dir) {
                if (extract) {
                    std::error_code ec;
                    std::filesystem::create_directories(std::filesystem::path(output_dir) / file.name,
                                                        ec);
                    if (ec) {
                        std::fprintf(stderr, "arc-ex: cannot create '%s': %s\n", file.name.c_str(),
                                     ec.message().c_str());
                        ++failures;
                    }
                }
                continue;
            }

            if (file.offset + file.size > data.size()) {
                std::fprintf(stderr, "arc-ex: '%s' outside its block\n", file.name.c_str());
                ++failures;
                continue;
            }
            const std::uint8_t* payload = data.data() + file.offset;
            const auto size = static_cast<std::size_t>(file.size);

            if (fa::crc32(payload, size) != file.crc) {
                std::fprintf(stderr, "arc-ex: '%s': CRC mismatch\n", file.name.c_str());
                ++failures;
                continue;
            }

            if (!extract) continue;

            const std::filesystem::path target = std::filesystem::path(output_dir) / file.name;
            std::error_code ec;
            if (target.has_parent_path()) {
                std::filesystem::create_directories(target.parent_path(), ec);
                if (ec) {
                    std::fprintf(stderr, "arc-ex: cannot create '%s': %s\n",
                                 target.parent_path().string().c_str(), ec.message().c_str());
                    ++failures;
                    continue;
                }
            }
            if (!overwrite) {
                std::error_code exists_ec;
                if (std::filesystem::exists(target, exists_ec)) continue;  // -o-: keep existing
            }
            std::ofstream out(target, std::ios::binary | std::ios::trunc);
            if (!out) {
                std::fprintf(stderr, "arc-ex: cannot write '%s'\n", target.string().c_str());
                ++failures;
                continue;
            }
            out.write(reinterpret_cast<const char*>(payload), static_cast<std::streamsize>(size));
            if (!out) {
                std::fprintf(stderr, "arc-ex: write error on '%s'\n", target.string().c_str());
                ++failures;
                continue;
            }
            out.close();

            written += size;
        }
    }

    if (failures != 0) {
        std::fprintf(stderr, "arc-ex: %zu problem(s)\n", failures);
        return 1;
    }
    if (extract) {
        std::printf("All OK: %llu byte(s) extracted into '%s'\n",
                    static_cast<unsigned long long>(written), output_dir.c_str());
    } else {
        std::printf("All OK: %zu file(s) verified\n", info.files.size());
    }
    return 0;
}

}  // namespace

static int run(int argc, char** argv);

int main(int argc, char** argv)
{
    install_interrupt_cleanup();
    std::string command_line;
    for (int i = 1; i < argc; ++i) {
        if (i > 1) command_line += ' ';
        command_line += argv[i];
    }

    // arc.ini event scripts (arc.*.lua in the working directory).
    std::string lua_error;
    const bool lua = fa::lua_init(".", lua_error);
    if (!lua && !lua_error.empty()) {
        std::fprintf(stderr, "arc-ex: warning: %s\n", lua_error.c_str());
    }
    fa::lua_event("ProgramStart", {{"command", command_line}});

    const int code = run(argc, argv);

    fa::lua_event("ProgramDone", {{"command", command_line}, {"exitcode", std::to_string(code)}});
    fa::lua_shutdown();
    return code;
}

static int run(int argc, char** argv)
{
    if (argc < 2) {
        print_usage(stderr);
        return 2;
    }

    const std::string_view command(argv[1]);

    if (command == "-h" || command == "--help") {
        print_usage(stdout);
        return 0;
    }
    if (command == "-V" || command == "--version") {
        print_version();
        return 0;
    }

    if (command == "lt") {
        if (argc < 3) {
            std::fprintf(stderr, "arc-ex: 'lt' needs an archive name\n");
            return 2;
        }
        fa::Archive archive;
        std::string error;
        if (!fa::Archive::open(argv[2], archive, error)) {
            std::fprintf(stderr, "arc-ex: %s\n", error.c_str());
            return 1;
        }
        const fa::ArchiveInfo& info = archive.info();
        std::printf("control blocks:\n");
        for (const auto& b : info.blocks) {
            std::printf("  type=%-2u pos=%-10llu orig=%-10llu comp=%-10llu %s\n", b.type,
                        static_cast<unsigned long long>(b.pos),
                        static_cast<unsigned long long>(b.orig_size),
                        static_cast<unsigned long long>(b.comp_size), b.method.c_str());
        }
        std::printf("data blocks:\n");
        for (const auto& b : info.data_blocks) {
            std::printf("  pos=%-10llu orig=%-10llu comp=%-10llu files=%-3zu %s\n",
                        static_cast<unsigned long long>(b.pos),
                        static_cast<unsigned long long>(b.orig_size),
                        static_cast<unsigned long long>(b.comp_size), b.file_count,
                        b.method.c_str());
        }
        std::printf("sfx_size=%llu locked=%d\n",
                    static_cast<unsigned long long>(info.sfx_size), info.locked ? 1 : 0);
        return 0;
    }

    if (command == "r") {
        std::string archive;
        std::string output;
        for (int i = 2; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            if (arg.rfind("-hp", 0) == 0) {
                fa::set_password(std::string(arg.substr(3)));
            } else if (arg.rfind("-p", 0) == 0 && arg.rfind("-dp", 0) != 0) {
                fa::set_password(std::string(arg.substr(2)));
            } else if (!arg.empty() && arg[0] == '-') {
                std::fprintf(stderr, "arc-ex: unknown option '%.*s'\n",
                             static_cast<int>(arg.size()), arg.data());
                return 2;
            } else if (archive.empty()) {
                archive = std::string(arg);
            } else {
                output = std::string(arg);
            }
        }
        if (archive.empty()) {
            std::fprintf(stderr, "arc-ex: usage: arc-ex r archive [output]\n");
            return 2;
        }
        if (output.empty()) {
            output = "fixed." + std::filesystem::path(archive).filename().string();
        }
        fa::RepairResult result;
        std::string error;
        if (!fa::repair_archive(archive, output, result, error)) {
            std::fprintf(stderr, "arc-ex: %s\n", error.c_str());
            return 1;
        }
        std::printf("%zu damaged sector(s), %zu repaired", result.damaged, result.repaired);
        if (result.groups_lost != 0) {
            std::printf(", %zu group(s) unrecoverable", result.groups_lost);
        }
        std::printf("\nRepaired archive saved to %s\n", output.c_str());
        return result.groups_lost == 0 ? 0 : 2;
    }

    if (command == "a" || command == "u" || command == "f" || command == "d") {
        // a/u/f/d archive[.arc] path... [-mMETHOD]
        std::string archive;
        std::vector<std::filesystem::path> inputs;
        std::vector<std::string> filespecs;
        bool recursive = false;
        fa::AddOptions options;
        std::string cfg_file;
        bool method_given = false;
        int threads = 0;
        std::string type_methods;
        for (int i = 2; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            if (arg.rfind("-ma", 0) == 0 && arg != "-max") {
                const std::string level = std::string(arg.substr(3));
                // -ma, -ma+ : level from the preset; -ma- : off; -maN : level N.
                std::string_view l = level;
                if (!l.empty() && l[0] == '=') l.remove_prefix(1);
                options.detect_level = (l.empty() || l == "+" || l == "--") ? -1
                                       : (l == "-")                         ? 0
                                                                            : std::atoi(std::string(l).c_str());
            } else if (arg.rfind("-mt", 0) == 0 && is_threads_option(arg.substr(3))) {
                // -mt<N>: threads, which also pick among the "(a|b||d)" preset
                // alternatives; -mt, -mt+ and -mt-- mean "all cpus", -mt- one.
                std::string_view n = arg.substr(3);
                if (!n.empty() && n[0] == '=') n.remove_prefix(1);
                threads = (n == "-") ? 1 : (n.empty() || n == "+" || n == "--") ? 0
                                                                                 : std::atoi(std::string(n).c_str());
            } else if (arg.rfind("-m$", 0) == 0 && arg.find('=') != std::string_view::npos) {
                // -m$type=method: a compressor for one file type.
                type_methods += "/" + std::string(arg.substr(2));
            } else if (arg.rfind("-m", 0) == 0 && arg.size() > 2) {
                options.method = std::string(arg.substr(2));
                method_given = true;
            } else if (arg.rfind("-dm", 0) == 0) {
                options.directory_method = std::string(arg.substr(3));
            } else if (arg.rfind("-ep", 0) == 0) {
                const std::string mode = std::string(arg.substr(3));
                options.path_mode = (mode == "--" ) ? 9 : std::atoi(mode.c_str());
            } else if (arg.rfind("-ae", 0) == 0) {
                options.encryption_algorithm = std::string(arg.substr(3));
            } else if (arg.rfind("-ap", 0) == 0) {
                options.archive_prefix = std::string(arg.substr(3));
            } else if (arg.rfind("-cfg", 0) == 0) {
                cfg_file = std::string(arg.substr(4));
            } else if (arg == "-r" || arg == "--recursive") {
                recursive = true;
            } else if (arg.rfind("-rr", 0) == 0) {
                options.recovery = std::string(arg.substr(3));
                options.recovery_present = true;
            } else if (arg.rfind("-hp", 0) == 0) {
                fa::set_password(std::string(arg.substr(3)));
                options.header_encryption = true;
            } else if (arg.rfind("-p", 0) == 0) {
                fa::set_password(std::string(arg.substr(2)));
            } else if (arg.rfind("-s", 0) == 0) {
                std::string solid_error;
                if (!parse_solid(std::string(arg.substr(2)), options.solid, solid_error)) {
                    std::fprintf(stderr, "arc-ex: %s\n", solid_error.c_str());
                    return 2;
                }
            } else if (arg == "--no-progress" || arg.rfind("-di", 0) == 0) {
                // Accepted, no effect yet.
            } else if (!arg.empty() && arg[0] == '-' && arg != "-") {
                std::fprintf(stderr, "arc-ex: unknown option '%.*s'\n",
                             static_cast<int>(arg.size()), arg.data());
                return 2;
            } else if (archive.empty()) {
                archive = std::string(arg);
            } else {
                filespecs.emplace_back(arg);
            }
        }
        if (command == "d") {
            // d takes names (and masks) inside the archive, not disk files.
            for (const auto& spec : filespecs) inputs.emplace_back(spec);
        } else if (!archive.empty()) {
            // a/u/f: with no file arguments FreeArc takes "*" (aDEFAULT_FILESPECS).
            if (filespecs.empty()) filespecs.emplace_back("*");
            inputs = expand_filespecs(filespecs, recursive);
            if (inputs.empty()) {
                std::fprintf(stderr, "arc-ex: warning: no files to %s, archive not %s\n",
                             command == "a" ? "add" : "process",
                             command == "a" ? "created" : "changed");
                return kExitWarnings;
            }
        }
        if (archive.empty() || inputs.empty()) {
            std::fprintf(stderr,
                         "arc-ex: usage: arc-ex %.1s archive.arc path... [-mMETHOD]\n",
                         command.data());
            return 2;
        }
        // Without -m, FreeArc uses preset 4 (aDEFAULT_COMPRESSOR in Options.hs).
        if (!method_given) options.method = "4";
        options.method += type_methods;

        // File classes and method definitions: arc.groups orders/classifies the
        // input files, arc.ini (optional) overrides the built-in presets.
        static fa::FileClasses classes;
        static fa::MethodTable table;
        std::string error;
        // Where FreeArc looks: the personal folder, then the program's folder
        // (Windows) or /etc/FreeArc (Unix); see config_places().
        for (const auto& candidate : config_places("arc.groups")) {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(candidate, ec)) continue;
            if (!classes.load(candidate, error)) {
                std::fprintf(stderr, "arc-ex: warning: %s\n", error.c_str());
            }
            break;
        }
        // -cfg: a path is used as given; a bare name or mask (default arc*.ini) is
        // looked for in the same places; -cfg- disables it.
        if (cfg_file != "-") {
            const std::string spec = cfg_file.empty() ? "arc*.ini" : cfg_file;
            for (const auto& ini : find_config_files(spec)) {
                if (!table.load_ini(ini, error)) {
                    std::fprintf(stderr, "arc-ex: warning: %s\n", error.c_str());
                }
            }
        }
        if (threads > 0) table.set_cpus(threads);
        options.table = &table;
        options.classes = &classes;

        fa::lua_event("CommandStart", {{"command", std::string(command)}});
        fa::lua_event("ArchiveStart", {{"arcname", archive}});
        const bool created =
            command == "a"
                ? fa::create_archive(archive, inputs, options, error)
                : fa::update_archive(archive, inputs,
                                     command == "u"   ? fa::UpdateMode::Update
                                     : command == "f" ? fa::UpdateMode::Freshen
                                                      : fa::UpdateMode::Delete,
                                     options, error);
        if (!created) {
            std::fprintf(stderr, "arc-ex: %s\n", error.c_str());
            return 1;
        }
        fa::lua_event("ArchiveDone", {{"arcname", archive}});
        fa::lua_event("CommandDone", {{"command", std::string(command)}});
        std::printf(command == "a" ? "Archive created: %s\n" : "Archive updated: %s\n",
                    archive.c_str());
        return 0;
    }

    if (command != "l" && command != "lb" && command != "t" && command != "x") {
        std::fprintf(stderr, "arc-ex: command '%.*s' is not implemented yet\n",
                     static_cast<int>(command.size()), command.data());
        return 2;
    }

    std::string archive_path;
    std::string output_dir = ".";
    std::vector<std::string> masks;
    std::vector<std::string> excludes;
    bool overwrite = true;
    bool add_dir = false;
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg.rfind("-hp", 0) == 0) {
            fa::set_password(std::string(arg.substr(3)));
        } else if (arg.rfind("-p", 0) == 0 && arg.rfind("-dp", 0) != 0) {
            fa::set_password(std::string(arg.substr(2)));
        } else if (arg.rfind("-dp", 0) == 0) {
            output_dir = std::string(arg.substr(3));
        } else if (arg.rfind("-x", 0) == 0 && arg.size() > 2) {
            excludes.emplace_back(arg.substr(2));
        } else if (arg == "-o-") {
            overwrite = false;
        } else if (arg == "-o+" || arg == "-y") {
            overwrite = true;
        } else if (arg == "-ad") {
            add_dir = true;
        } else if (!arg.empty() && arg[0] == '-') {
            std::fprintf(stderr, "arc-ex: unknown option '%.*s'\n", static_cast<int>(arg.size()),
                         arg.data());
            return kExitFatal;
        } else if (archive_path.empty()) {
            archive_path = std::string(arg);
        } else {
            masks.emplace_back(arg);
        }
    }

    if (archive_path.empty()) {
        std::fprintf(stderr, "arc-ex: '%.*s' needs an archive name\n",
                     static_cast<int>(command.size()), command.data());
        return 2;
    }

    // Format consistency guard: if someone changes the header constants, the
    // binary says so instead of writing invalid archives.
    static_assert(fa::format::kSignature.size() == 4);
    static_assert(fa::format::kHeaderBlockSize == 8);

    fa::Archive archive;
    std::string error;

    if (command == "t" || command == "x") {
        bool cancelled = false;
        const bool extract = command == "x";
        bool ok = false;
        if (extract) {
            if (add_dir) {
                // -ad: extract under a directory named after the archive.
                const std::string stem = std::filesystem::path(archive_path).filename().string();
                const std::size_t dot = stem.find_last_of('.');
                output_dir = (std::filesystem::path(output_dir) /
                              (dot == std::string::npos ? stem : stem.substr(0, dot)))
                                 .string();
            }
            fa::ExtractOptions options;
            options.output_dir = output_dir;
            options.masks = masks;
            options.excludes = excludes;
            options.overwrite = overwrite;
            ok = fa::extract_archive(archive_path, options, nullptr, cancelled, error);
        } else {
            ok = fa::test_archive(archive_path, nullptr, cancelled, error);
        }
        if (!ok) {
            if (cancelled) {
                std::fprintf(stderr, "arc-ex: cancelled\n");
                return kExitFatal;
            }
            std::fprintf(stderr, "arc-ex: %s\n", error.c_str());
            return error.find("password") != std::string::npos ? kExitBadPassword : kExitFatal;
        }
        std::printf(extract ? "All OK: extracted into '%s'\n" : "All OK\n", output_dir.c_str());
        return kExitSuccess;
    }

    if (!fa::Archive::open(archive_path, archive, error)) {
        std::fprintf(stderr, "arc-ex: %s\n", error.c_str());
        return error.find("password") != std::string::npos ? kExitBadPassword : kExitFatal;
    }

    if (command == "l") return list_archive(archive.info());
    if (command == "lb") {
        for (const auto& file : archive.info().files) {
            std::printf("%s\n", file.name.c_str());
        }
        return 0;
    }
    if (add_dir) {
        // -ad: extract under a directory named after the archive.
        const std::string stem = std::filesystem::path(archive_path).filename().string();
        const std::size_t dot = stem.find_last_of('.');
        output_dir = (std::filesystem::path(output_dir) /
                      (dot == std::string::npos ? stem : stem.substr(0, dot)))
                         .string();
    }
    return process_archive(archive, output_dir, command == "x", masks, excludes, overwrite);
}
