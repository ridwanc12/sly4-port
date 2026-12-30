#pragma once
// Which blocks of the translated code have run, to see what no test has reached yet. Only in a build with SLY4_GEN_COVER.
#include <cstdint>
#include <string>

namespace sly4 {

// Each generated file has one byte for each of its lines and sets it when the block on that line runs.
bool cover_file(const char* source, const uint8_t* lines, uint32_t count);
// Adds one line of text for each generated file: its name and the lines that ran. tools/play/cover.py reads it.
bool write_coverage(const std::string& file);

}  // namespace sly4
