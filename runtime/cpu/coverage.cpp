#include "cpu/coverage.h"

#include <cstdio>
#include <filesystem>
#include <vector>

namespace sly4 {
namespace {

struct Source {
    std::string name;
    const uint8_t* lines;
    uint32_t count;
};

std::vector<Source>& sources() {
    static std::vector<Source> s;
    return s;
}

}  // namespace

bool cover_file(const char* source, const uint8_t* lines, uint32_t count) {
    sources().push_back({std::filesystem::path(source).filename().string(), lines, count});
    return true;
}

bool write_coverage(const std::string& file) {
    std::FILE* f = sources().empty() ? nullptr : std::fopen(file.c_str(), "ab");
    if (!f) return false;
    for (const Source& s : sources()) {
        std::fputs(s.name.c_str(), f);
        for (uint32_t i = 0; i < s.count; ++i)
            if (s.lines[i]) std::fprintf(f, " %u", i);
        std::fputc('\n', f);
    }
    return std::fclose(f) == 0;
}

}  // namespace sly4
