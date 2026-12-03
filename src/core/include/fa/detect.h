#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace fa {

// One file to classify: its name, its arc.groups type and its contents.
struct DetectInput {
    std::string name;
    std::string group_type;  // FileClasses::classify()
    const unsigned char* data = nullptr;
    std::uint64_t size = 0;
};

// FreeArc's file-type detection (ArhiveFileList.hs, splitFileTypes): each
// file gets "" (the default compressor) or one of `types` (the file types the
// method has its own compressor for). With `level` <= 1, or when none of
// `types` can be detected from content, only arc.groups decides; otherwise
// files are grouped by extension (up to 2 MB per group) and sampled with
// FreeArc's own detectors ($text, $compressed, multimedia).
std::vector<std::string> detect_file_types(const std::vector<DetectInput>& files,
                                           const std::vector<std::string>& types, int level);

// The detection level used when -ma is not given: the preset digit, else 4.
int default_detect_level(const std::string& method);

}  // namespace fa
