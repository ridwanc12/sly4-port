#pragma once

#include <string>

namespace sly4 {

// settings.ini in the data folder. Only a run with a window uses it, options of the command line go before it.
enum class ButtonNames { Auto, PlayStation, Xbox };

struct Settings {
    bool fullscreen = true;
    double scale = 0;  // size of the picture in PS3 pictures (1280x720), 0 = fits the screen
    bool vsync = true;
    bool vibration = true;
    int volume = 100;
    ButtonNames buttons = ButtonNames::Auto;  // on the button pictures of the game; auto = like the controller
};

Settings parse_settings(const std::string& text);
std::string default_settings_text();
// The same text with another value for one key. The rest of the file, with the notes of its owner, stays.
std::string with_setting(const std::string& text, const std::string& key, const std::string& value);
double scale_for_screen(int width, int height);

// Makes the file when it is not there.
Settings load_settings(const std::string& path);
void store_setting(const std::string& path, const std::string& key, const std::string& value);
std::string setting_value(const Settings& s, const std::string& key);  // like it stands in the file

}  // namespace sly4
