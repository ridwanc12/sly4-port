// Xbox names on the button pictures of the game: A B X Y, LB RB, LT RT, LS RS.
#pragma once

#include <cstdint>
#include <vector>

namespace sly4::rsx {

enum class ButtonSheet { None, Flat, Moving, MovingTrigger };

void set_xbox_buttons(bool on);  // any thread; the pictures change with the next frame
bool xbox_buttons();

constexpr uint32_t kButtonSheetSize = 512;  // width and height

// Which sheet of button pictures these DXT5 blocks are.
ButtonSheet button_sheet(const std::vector<uint8_t>& blocks);
// The sheet with the names on it, as RGBA pixels of 8 bits each.
std::vector<uint8_t> with_xbox_buttons(ButtonSheet sheet, const std::vector<uint8_t>& blocks);

}  // namespace sly4::rsx
