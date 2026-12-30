// Checksums of the files of a save. The console finds a damaged save itself, the game does not look.
#pragma once

#include <filesystem>
#include <map>
#include <string>

namespace sly4 {

inline constexpr const char* kSaveChecksums = "CHECKSUMS";

// The content of the file kSaveChecksums, for files by name.
std::string save_checksums(const std::map<std::string, std::string>& files);

// False also for a save without checksums, from before they existed.
bool save_is_damaged(const std::filesystem::path& save);

}  // namespace sly4
