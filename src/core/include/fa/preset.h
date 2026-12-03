#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace fa {

// FreeArc's file classes (arc.groups), as Cmdline.hs reads them: headers
// ("$text", "$exe", ...) followed by masks. The first matching mask gives the
// file its type; unmatched files take the type at the "$default" pseudo-header
// ("$binary" when there is no groups file).
class FileClasses {
public:
    bool load(const std::filesystem::path& path, std::string& error);
    // The file's type ("$text", "$exe", ...); `matched` says whether a mask
    // matched (false: the "$default" type was used).
    std::string classify(const std::string& name, bool* matched = nullptr) const;
    // The file's group: the position of the matching mask in arc.groups, or of
    // "$default" for unmatched files. Solid archives are sorted by it.
    std::size_t group_index(const std::string& name) const;

private:
    struct Mask {
        std::string pattern;
        std::string type;
    };
    std::vector<Mask> masks_;
    std::string default_type_ = "$binary";
    std::size_t default_index_ = 0;  // masks before "$default"
};

// FreeArc's method definitions, resolved as Compression.hs's decode_method
// does: arc.ini's "[Compression methods]" first, then the built-in table;
// first match wins, lines without '#' before lines with '#'; "(a|b||d)"
// alternatives chosen by the number of cpus.
class MethodTable {
public:
    MethodTable();  // cpus = hardware threads

    // Adds the "[Compression methods]" section of an arc.ini (ahead of the
    // built-in definitions).
    bool load_ini(const std::filesystem::path& path, std::string& error);

    // The cpu count that selects among "(a|b||d)" alternatives (-mt).
    void set_cpus(int cpus);
    int cpus() const { return cpus_; }

    // Expands a method ("5", "5x", "lzma:16mb", "4/$obj=2b") into a chain per
    // file type: "" is the default, then "$obj", "$text", "$wav", ...
    std::map<std::string, std::string> decode(const std::string& method) const;

    // The chain `method` uses for a file of `file_type` (the default when the
    // method has no entry for that type).
    std::string resolve(const std::string& method, const std::string& file_type) const;

private:
    int cpus_ = 1;
    std::vector<std::string> user_lines_;

    std::string select_by_cpus(const std::string& text) const;
    std::vector<std::pair<std::string, std::string>> prepared() const;
};

}  // namespace fa
