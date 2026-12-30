// The button pictures of the game, changed to fit the controller of the player: Xbox names (A B X Y, LB RB, LT RT, LS RS), and the
// right stick in place of a tilted controller.
#pragma once

#include <cstdint>
#include <vector>

namespace sly4::rsx {

enum class ButtonSheet { None, Flat, Moving, MovingTrigger, Tilt };

// Any thread. The pictures change with the next frame. stick_tilts: the controller has no motion sensor (kernel/pad_motion.h).
void set_button_pictures(bool xbox_names, bool stick_tilts);
// Whether this sheet needs changes for the controller.
bool changes_buttons(ButtonSheet sheet);

// Which sheet of button pictures these DXT5 blocks are.
ButtonSheet button_sheet(const std::vector<uint8_t>& blocks);
// The changed sheet, as RGBA pixels of 8 bits each.
std::vector<uint8_t> changed_buttons(ButtonSheet sheet, const std::vector<uint8_t>& blocks);

}  // namespace sly4::rsx
