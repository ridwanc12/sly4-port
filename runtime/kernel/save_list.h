// The list of saves that the console shows when the game wants to save or to load. The program shows it and gives the choice.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sly4 {

struct SaveEntry {
    std::string dir, title, detail;
    int64_t time = 0;     // seconds since 1970
    bool is_new = false;  // a place for a new save
};
struct SaveList {
    uint64_t number = 0;  // a new one for each list
    bool to_save = false;
    std::vector<SaveEntry> entries;
    size_t focus = 0;
};

// Any thread. Without a window, the entry with the focus is the choice.
void set_save_list_window(bool there);
std::optional<SaveList> open_save_list();
void answer_save_list(uint64_t number, std::optional<size_t> choice);  // nothing = back

// Waits for the player. Nothing = back, or there was no save.
std::optional<size_t> ask_save_list(SaveList list);

}  // namespace sly4
