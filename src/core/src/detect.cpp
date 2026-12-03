#include "fa/detect.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <sstream>

// FreeArc's data-type detectors (src/codecs/MM/mmdet.cpp), C linkage.
extern "C" {
int detect_mm_bytes(int mode, int filesize);
int detect_mm(int mode, void* buf, int bufsize);
int detect_mm_header(int mode, void* buf, int bufsize);
void detect_datatype(unsigned char* buf, int bufsize, char* type);
}

namespace fa {
namespace {

constexpr std::uint64_t kGroupSize = 2u << 20;  // aGROUP_SIZE
constexpr std::size_t kChunks = 5;              // aCHUNKS
constexpr std::uint64_t kChunkSize = 64u << 10; // aCHUNK_SIZE

std::vector<std::string> words(const std::string& text)
{
    std::istringstream in(text);
    std::vector<std::string> out;
    for (std::string w; in >> w;) out.push_back(w);
    return out;
}

bool contains(const std::vector<std::string>& list, const std::string& x)
{
    return std::find(list.begin(), list.end(), x) != list.end();
}

std::string lower_extension(const std::string& name)
{
    const std::size_t slash = name.find_last_of('/');
    const std::string base = slash == std::string::npos ? name : name.substr(slash + 1);
    const std::size_t dot = base.find_last_of('.');
    std::string ext = dot == std::string::npos ? std::string() : base.substr(dot + 1);
    std::transform(ext.begin(), ext.end(), ext.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

int clip_int(std::uint64_t n)
{
    return n > 0x7fffffffu ? 0x7fffffff : static_cast<int>(n);
}

class Detector {
public:
    Detector(const std::vector<DetectInput>& files, const std::vector<std::string>& types,
             int level)
        : files_(files), types_(types), level_(level)
    {
        char buf[1000] = {};
        detect_datatype(nullptr, 0, buf);
        detectable_ = words(buf);
    }

    // The type of every file: "" (default compressor) or one of `types`.
    std::vector<std::string> run()
    {
        std::vector<std::string> result(files_.size());
        for (std::size_t i = 0; i < files_.size(); ++i) result[i] = group_type_of(i);

        // quick_and_dirty: detection off, or no compressor for a detectable type.
        bool useful = false;
        for (const auto& t : types_) useful = useful || contains(detectable_, t);
        if (level_ <= 1 || !useful) return result;

        // Groups of the same extension and at most aGROUP_SIZE bytes, in order.
        std::size_t start = 0;
        while (start < files_.size()) {
            std::size_t end = start + 1;
            std::uint64_t size = files_[start].size;
            const std::string ext = lower_extension(files_[start].name);
            while (end < files_.size() && lower_extension(files_[end].name) == ext &&
                   size + files_[end].size <= kGroupSize) {
                size += files_[end].size;
                ++end;
            }
            std::vector<std::size_t> group;
            for (std::size_t i = start; i < end; ++i) group.push_back(i);
            group_type(group, result);
            start = end;
        }
        return result;
    }

private:
    const std::vector<DetectInput>& files_;
    const std::vector<std::string>& types_;
    int level_;
    std::vector<std::string> detectable_;

    // cfType: the arc.groups type if the method has a compressor for it.
    std::string group_type_of(std::size_t i) const
    {
        return contains(types_, files_[i].group_type) ? files_[i].group_type : std::string();
    }

    // getDefaultType: types we can detect ($text, $compressed) start as $binary.
    std::string default_type(std::size_t i) const
    {
        const std::string t = group_type_of(i);
        return (t.empty() || contains(detectable_, t)) ? std::string("$binary") : t;
    }

    // bestType: the common answer when (nearly) all probes agree.
    static std::string best_type(const std::vector<std::string>& data_types)
    {
        std::vector<std::string> x;
        for (const auto& t : data_types) {
            if (t != "default") x.push_back(t);
        }
        const std::size_t lenx = x.size();
        const std::size_t total = data_types.size();
        const bool same = !x.empty() && std::all_of(x.begin(), x.end(),
                                                    [&](const std::string& t) { return t == x[0]; });
        if (same && (lenx == total || (total >= kChunks && lenx == total - 1) ||
                     lenx * 12 >= total * 11)) {
            return x[0];
        }
        return "default";
    }

    // chooseType: the first word of the best answer that has a compressor.
    std::string choose_type(const std::vector<std::string>& data_types,
                            const std::string& fallback) const
    {
        std::string best = best_type(data_types);
        if (best == "default") best = fallback;
        for (const auto& w : words(best)) {
            if (contains(types_, w)) return w;
        }
        return "";
    }

    bool is_mm_type(const std::string& t) const { return t == "$wav" || t == "$bmp"; }

    // check: multimedia first (only for $wav/$bmp files), then $text/$compressed
    // at each probe position.
    std::vector<std::string> check(const std::string& fallback, std::uint64_t blocksize,
                                   const std::vector<std::uint64_t>& positions,
                                   std::size_t i) const
    {
        const auto& f = files_[i];
        const std::uint64_t filesize = f.size;
        if (is_mm_type(fallback)) {
            std::vector<unsigned char> head(f.data, f.data + std::min<std::uint64_t>(1024, filesize));
            if (detect_mm_header(level_, head.data(), static_cast<int>(head.size())) != 0) {
                return {fallback};
            }
            const std::uint64_t size = clip_int(filesize);
            const std::uint64_t bytes = static_cast<std::uint64_t>(
                std::max(0, detect_mm_bytes(level_, static_cast<int>(size))));
            const std::uint64_t pos = (size - std::min(bytes, size)) / 2;
            const std::uint64_t len = std::min(bytes, filesize - std::min(pos, filesize));
            std::vector<unsigned char> mid(f.data + pos, f.data + pos + len);
            if (detect_mm(level_, mid.data(), static_cast<int>(mid.size())) != 0) return {fallback};
        }
        std::vector<std::string> out;
        for (const auto pos : positions) {
            const std::uint64_t at = std::min(pos, filesize);
            const std::uint64_t len = std::min(blocksize, filesize - at);
            std::vector<unsigned char> chunk(f.data + at, f.data + at + len);
            char type[100] = {};
            detect_datatype(chunk.data(), static_cast<int>(chunk.size()), type);
            out.push_back(type);
        }
        return out;
    }

    void group_type(const std::vector<std::size_t>& files, std::vector<std::string>& result)
    {
        if (files.size() == 1) {
            const std::size_t i = files[0];
            const std::string fallback = default_type(i);
            const std::uint64_t filesize = files_[i].size;
            const std::uint64_t chunks = filesize / kChunkSize + 1;
            const std::uint64_t n =
                chunks < kChunks
                    ? chunks
                    : static_cast<std::uint64_t>(std::llround(std::sqrt(double(kChunks * chunks))));
            const std::uint64_t blocksize = std::min(kChunkSize, filesize / n);
            const std::uint64_t step = (filesize - n * blocksize) / n;
            std::vector<std::uint64_t> positions;
            for (std::uint64_t k = 0; k < n; ++k) positions.push_back(k * (blocksize + step));
            result[i] = choose_type(check(fallback, blocksize, positions, i), fallback);
            return;
        }

        const std::string fallback = default_type(files[0]);
        std::vector<std::vector<std::size_t>> subgroups;
        std::vector<std::size_t> to_try;
        if (files.size() <= kChunks) {
            for (const auto i : files) {
                subgroups.push_back({i});
                to_try.push_back(i);
            }
        } else {
            // aCHUNKS parts of about equal total size; probe the largest of each.
            std::uint64_t total = 0;
            for (const auto i : files) total += files_[i].size;
            const std::uint64_t part = total / kChunks;
            std::vector<std::size_t> current;
            std::uint64_t acc = 0;
            for (const auto i : files) {
                current.push_back(i);
                acc += files_[i].size;
                if (acc >= part && part > 0) {
                    subgroups.push_back(current);
                    current.clear();
                    acc = 0;
                }
            }
            if (!current.empty()) subgroups.push_back(current);
            for (const auto& g : subgroups) {
                to_try.push_back(*std::max_element(g.begin(), g.end(), [&](auto a, auto b) {
                    return files_[a].size < files_[b].size;
                }));
            }
        }
        std::vector<std::string> data_types;
        for (const auto i : to_try) {
            const auto t = check(fallback, kChunkSize, {0}, i);
            data_types.insert(data_types.end(), t.begin(), t.end());
        }
        const bool same = std::all_of(data_types.begin(), data_types.end(),
                                      [&](const std::string& t) { return t == data_types[0]; });
        if (!same) {
            for (const auto& g : subgroups) group_type(g, result);
            return;
        }
        const std::string typ = choose_type(data_types, fallback);
        for (const auto i : files) result[i] = typ;
    }
};

}  // namespace

std::vector<std::string> detect_file_types(const std::vector<DetectInput>& files,
                                           const std::vector<std::string>& types, int level)
{
    return Detector(files, types, level).run();
}

int default_detect_level(const std::string& method)
{
    // Cmdline.hs: the digit that starts or ends a short alphabetic name ("5",
    // "5x", "x5"), 9 for "mx"/"max", otherwise 4.
    const std::string main = method.substr(0, method.find('/'));
    auto alpha = [](const std::string& s) {
        return std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isalpha(c) != 0; });
    };
    if (!main.empty() && main.size() <= 3) {
        if (std::isdigit(static_cast<unsigned char>(main.front())) && alpha(main.substr(1))) {
            return main.front() - '0';
        }
        if (std::isdigit(static_cast<unsigned char>(main.back())) &&
            alpha(main.substr(0, main.size() - 1))) {
            return main.back() - '0';
        }
    }
    if (main == "mx" || main == "max") return 9;
    return 4;
}

}  // namespace fa
