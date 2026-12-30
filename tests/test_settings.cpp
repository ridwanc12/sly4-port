#include "check.h"

#include "../app/settings.h"

using namespace sly4;

TEST(settings_default_text_gives_the_defaults) {
    const Settings a = parse_settings(default_settings_text()), b;
    CHECK_EQ(a.fullscreen, b.fullscreen);
    CHECK_EQ(a.scale, b.scale);
    CHECK_EQ(a.vsync, b.vsync);
    CHECK_EQ(a.vibration, b.vibration);
    CHECK_EQ(a.volume, b.volume);
    CHECK(a.buttons == b.buttons);
}

TEST(settings_values_come_back_from_their_text) {
    Settings s;
    s.fullscreen = s.vsync = s.vibration = false, s.scale = 1.5, s.volume = 35, s.buttons = ButtonNames::Xbox;
    std::string text = default_settings_text();
    for (const char* key : {"fullscreen", "scale", "vsync", "vibration", "volume", "buttons"}) text = with_setting(text, key, setting_value(s, key));
    const Settings back = parse_settings(text);
    CHECK(!back.fullscreen && !back.vsync && !back.vibration && back.scale == 1.5 && back.volume == 35 && back.buttons == ButtonNames::Xbox);
    CHECK_EQ(setting_value(Settings(), "scale"), std::string("auto"));
}

TEST(settings_read_values_and_keep_defaults_for_bad_ones) {
    const Settings s = parse_settings("  fullscreen=off\r\nscale = 2\n# vsync = off\nvibration = maybe\nvolume = 250\nother = 1\nvolume = 40");
    CHECK_EQ(s.fullscreen, false);
    CHECK_EQ(s.scale, 2.0);
    CHECK_EQ(s.vsync, true);
    CHECK_EQ(s.vibration, true);
    CHECK_EQ(s.volume, 40);
}

TEST(settings_change_one_line_only) {
    const std::string text = "# mine\r\nfullscreen = on\r\nvolume = 70\r\n";
    CHECK_EQ(with_setting(text, "fullscreen", "off"), std::string("# mine\r\nfullscreen = off\r\nvolume = 70\r\n"));
    CHECK_EQ(with_setting("volume = 70", "vsync", "off"), std::string("volume = 70\r\nvsync = off\r\n"));
    CHECK_EQ(with_setting("", "vsync", "off"), std::string("vsync = off\r\n"));
}

TEST(settings_scale_fits_the_screen) {
    CHECK_EQ(scale_for_screen(1920, 1080), 1.5);
    CHECK_EQ(scale_for_screen(1920, 1200), 1.5);
    CHECK_EQ(scale_for_screen(3440, 1440), 2.0);
    CHECK_EQ(scale_for_screen(1024, 768), 1.0);
    CHECK_EQ(scale_for_screen(7680, 4320), 4.0);
}
