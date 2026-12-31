// The menu of the port on top of the game: settings, back to the game, quit. The game pauses while it is open, because
// it gets the same event as from the menu of the console.
#pragma once

#include <deque>
#include <optional>
#include <string>

#include <SDL3/SDL.h>

#include "gpu/vulkan_context.h"
#include "kernel/message_dialog.h"
#include "kernel/save_list.h"
#include "settings.h"

namespace sly4 {

class Menu {
public:
    bool init(SDL_Window* window, VulkanContext& gpu);
    void shutdown();
    bool is_open() const { return open_; }
    void open();
    void close();
    void handle(const SDL_Event& ev);

    struct Change {
        std::string key;     // of the setting that has a new value, or empty
        bool store = false;  // false while a slider still moves
        bool closed = false, quit = false;
    };
    Change update(Settings& s);  // one picture of the menu and the notes, which the next draw_frame shows
    // Shows a note at the top of the screen for a few seconds.
    void tell(const std::string& title, const std::string& text);
    // A message of the system, which the player answers. It waits while the menu is open.
    void show(const std::optional<Message>& message);
    void show(const std::optional<SaveList>& saves);
    bool takes_input() const { return open_ || message_ || saves_; }
    bool is_visible() const { return takes_input() || !notes_.empty(); }

private:
    void fit(float height);
    void draw_menu(Settings& s, Change& change);
    void draw_note();
    void draw_message();
    void draw_saves();
    void appear();
    struct Note {
        std::string title, text;
        uint64_t since = 0;  // ms, 0 = waits for the one before
    };
    std::deque<Note> notes_;
    SDL_Window* window_ = nullptr;
    VulkanContext* gpu_ = nullptr;
    std::optional<Message> message_;
    std::optional<SaveList> saves_;
    size_t chosen_ = 0;  // the save that the question is about
    bool open_ = false, appears_ = false;
    bool busy_ = false;  // a list or a question was open in the last picture, so the cancel button belongs to it
    float height_ = 0;
};

}  // namespace sly4
