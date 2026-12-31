#include <thread>

#include "check.h"
#include "kernel/save_list.h"

using namespace sly4;

namespace {

SaveList two_saves() {
    SaveList list;
    list.entries.resize(2);
    list.entries[0].dir = "A", list.entries[1].dir = "B";
    list.focus = 1;
    return list;
}

// What the game gets when the player answers.
template <typename Answer>
std::optional<size_t> play(Answer answer) {
    set_save_list_window(true);
    std::optional<size_t> choice;
    std::thread game([&] { choice = ask_save_list(two_saves()); });
    while (!open_save_list()) std::this_thread::yield();
    answer(*open_save_list());
    game.join();
    set_save_list_window(false);
    return choice;
}

}  // namespace

TEST(save_list_without_a_window_takes_the_focus) {
    CHECK(ask_save_list(two_saves()) == std::optional<size_t>(1));
    CHECK(!ask_save_list({}));
    CHECK(!open_save_list());
}

TEST(save_list_waits_for_the_choice) {
    const auto choice = play([](const SaveList& list) {
        CHECK(list.entries.size() == 2 && list.entries[1].dir == "B");
        answer_save_list(list.number + 1, 0);  // an answer for another list
        answer_save_list(list.number, 2);      // no such entry
        CHECK(open_save_list().has_value());
        answer_save_list(list.number, 0);
    });
    CHECK(choice == std::optional<size_t>(0));
    CHECK(!open_save_list());
}

TEST(save_list_can_be_left) {
    CHECK(!play([](const SaveList& list) { answer_save_list(list.number, {}); }));
}
