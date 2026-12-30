#include "kernel/save_check.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <optional>

namespace sly4 {
namespace {

constexpr size_t kDigits = 16;

// FNV-1a, 64 bits.
std::string checksum(const std::string& bytes) {
    uint64_t h = 0xCBF29CE484222325;
    for (const char b : bytes) h = (h ^ uint8_t(b)) * 0x100000001B3;
    char text[kDigits + 1];
    std::snprintf(text, sizeof(text), "%016llX", static_cast<unsigned long long>(h));
    return text;
}

std::optional<std::string> content(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::nullopt;
    return std::string(std::istreambuf_iterator<char>(f), {});
}

}  // namespace

std::string save_checksums(const std::map<std::string, std::string>& files) {
    std::string lines;
    for (const auto& [name, bytes] : files) lines += checksum(bytes) + " " + name + "\n";
    return lines;
}

bool save_is_damaged(const std::filesystem::path& save) {
    std::ifstream lines(save / kSaveChecksums, std::ios::binary);
    for (std::string line; std::getline(lines, line);) {
        if (line.size() < kDigits + 2) return true;
        const std::optional<std::string> bytes = content(save / line.substr(kDigits + 1));
        if (!bytes || checksum(*bytes) != line.substr(0, kDigits)) return true;
    }
    return false;
}

}  // namespace sly4
