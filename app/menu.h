// The menu of the port on top of the game: settings, back to the game, quit. The game pauses while it is open, because
// it gets the same event as from the menu of the console.
#pragma once

#include <string>

#include <SDL3/SDL.h>

#include "gpu/vulkan_context.h"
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
        bool quit = false;
    };
    Change update(Settings& s);  // one picture of the menu, which the next draw_frame shows

private:
    void fit(float height);
    SDL_Window* window_ = nullptr;
    VulkanContext* gpu_ = nullptr;
    bool open_ = false, appears_ = false;
    bool busy_ = false;  // a list or a question was open in the last picture, so the cancel button belongs to it
    float height_ = 0;
};

}  // namespace sly4
