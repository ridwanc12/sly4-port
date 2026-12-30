#include "settings.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

#include "core/log.h"

namespace sly4 {
namespace {

std::string trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

// Calls line(first, last, key, value) for each "key = value", with its place in the text.
template <class F>
void each_setting(const std::string& text, F&& line) {
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        const std::string s = text.substr(at, end - at);
        const size_t equals = s.find('=');
        if (const std::string t = trim(s); !t.empty() && t[0] != '#' && t[0] != ';' && equals != std::string::npos)
            line(at, end, trim(s.substr(0, equals)), trim(s.substr(equals + 1)));
        at = end + 1;
    }
}

std::string read_file(const std::string& path) {
    std::ifstream f(std::filesystem::path(path), std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

bool write_file(const std::string& path, const std::string& text) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    std::ofstream f(std::filesystem::path(path), std::ios::binary);
    f << text;
    return bool(f.flush());
}

}  // namespace

Settings parse_settings(const std::string& text) {
    Settings s;
    each_setting(text, [&](size_t, size_t, const std::string& key, const std::string& value) {
        const auto flag = [&](bool& to) {
            if (value == "on" || value == "1" || value == "true" || value == "yes") to = true;
            else if (value == "off" || value == "0" || value == "false" || value == "no") to = false;
            else SLY4_WARN("settings: %s = %s is not on or off", key.c_str(), value.c_str());
        };
        char* end = nullptr;
        const double number = std::strtod(value.c_str(), &end);
        const bool is_number = !value.empty() && *end == 0;
        if (key == "fullscreen") flag(s.fullscreen);
        else if (key == "vsync") flag(s.vsync);
        else if (key == "vibration") flag(s.vibration);
        else if (key == "scale" && value == "auto") s.scale = 0;
        else if (key == "scale" && is_number && number >= 0.5 && number <= 4) s.scale = number;
        else if (key == "buttons" && value == "auto") s.buttons = ButtonNames::Auto;
        else if (key == "buttons" && value == "playstation") s.buttons = ButtonNames::PlayStation;
        else if (key == "buttons" && value == "xbox") s.buttons = ButtonNames::Xbox;
        else if (key == "volume" && is_number && number >= 0 && number <= 100) s.volume = int(number);
        else SLY4_WARN("settings: %s = %s is not known", key.c_str(), value.c_str());
    });
    return s;
}

std::string default_settings_text() {
    return "# Settings of Sly 4. Changes in this file work from the next start. F1 opens the same settings in the game.\r\n"
           "\r\n"
           "# on = the whole screen, off = a window. Alt+Enter changes it in the game.\r\n"
           "fullscreen = on\r\n"
           "\r\n"
           "# Size of the picture: auto fits your screen. 1 = 1280x720 like the PS3, 1.5 = 1920x1080, 2 = 2560x1440, 3 = 4K.\r\n"
           "scale = auto\r\n"
           "\r\n"
           "# off can show a torn picture, but reacts a little faster.\r\n"
           "vsync = on\r\n"
           "\r\n"
           "vibration = on\r\n"
           "\r\n"
           "# The button pictures in the game: auto (like your controller), playstation or xbox.\r\n"
           "buttons = auto\r\n"
           "\r\n"
           "# 0 to 100\r\n"
           "volume = 100\r\n";
}

std::string with_setting(const std::string& text, const std::string& key, const std::string& value) {
    size_t from = std::string::npos, to = 0;
    each_setting(text, [&](size_t first, size_t last, const std::string& k, const std::string&) {
        if (k == key) from = first, to = last;
    });
    const std::string line = key + " = " + value;
    if (from == std::string::npos) return text + (text.empty() || text.back() == '\n' ? "" : "\r\n") + line + "\r\n";
    if (to > from && text[to - 1] == '\r') --to;
    return text.substr(0, from) + line + text.substr(to);
}

double scale_for_screen(int width, int height) {
    return std::clamp(std::min(width / 1280.0, height / 720.0), 1.0, 4.0);
}

Settings load_settings(const std::string& path) {
    std::error_code ec;
    if (!std::filesystem::exists(std::filesystem::path(path), ec) && !write_file(path, default_settings_text()))
        SLY4_WARN("settings: cannot write %s", path.c_str());
    return parse_settings(read_file(path));
}

std::string setting_value(const Settings& s, const std::string& key) {
    if (key == "volume") return std::to_string(s.volume);
    if (key == "buttons") return s.buttons == ButtonNames::Auto ? "auto" : s.buttons == ButtonNames::Xbox ? "xbox" : "playstation";
    if (key == "scale") {
        std::ostringstream text;
        text << s.scale;
        return s.scale > 0 ? text.str() : "auto";
    }
    return (key == "fullscreen" ? s.fullscreen : key == "vsync" ? s.vsync : s.vibration) ? "on" : "off";
}

void store_setting(const std::string& path, const std::string& key, const std::string& value) {
    if (!write_file(path, with_setting(read_file(path), key, value))) SLY4_WARN("settings: cannot write %s", path.c_str());
}

}  // namespace sly4
