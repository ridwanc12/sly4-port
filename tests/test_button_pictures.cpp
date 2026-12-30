#include "check.h"
#include "gpu/button_pictures.h"

#include <algorithm>
#include <array>
#include <vector>

using namespace sly4::rsx;

namespace {

using Block = std::array<uint8_t, 16>;

// A sheet with the same DXT5 block everywhere.
std::vector<uint8_t> sheet_of(const Block& block) {
    std::vector<uint8_t> blocks;
    for (uint32_t i = 0; i < kButtonSheetSize * kButtonSheetSize / 16; ++i) blocks.insert(blocks.end(), block.begin(), block.end());
    return blocks;
}

constexpr Block kGray{255, 255, 0, 0, 0, 0, 0, 0, 0x10, 0x84, 0x10, 0x84, 0, 0, 0, 0};

bool is(const std::vector<uint8_t>& pixels, int x, int y, std::array<int, 4> want) {
    const uint8_t* p = &pixels[(size_t(y) * kButtonSheetSize + x) * 4];
    return p[0] == want[0] && p[1] == want[1] && p[2] == want[2] && p[3] == want[3];
}

}  // namespace

TEST(button_pictures_unpack_dxt5) {
    // Alpha 200 and 60, red and blue; the first pixels use the numbers 0, 1, 2, 3 of the colors and 0, 1, 2, 7 of the alpha.
    const Block block{200, 60, 0x88, 0x0E, 0, 0, 0, 0, 0x00, 0xF8, 0x1F, 0x00, 0xE4, 0, 0, 0};
    const std::vector<uint8_t> pixels = with_xbox_buttons(ButtonSheet::None, sheet_of(block));
    CHECK_EQ(pixels.size(), size_t(kButtonSheetSize) * kButtonSheetSize * 4);
    for (const int at : {0, 4, 508}) {
        CHECK(is(pixels, at, at, {255, 0, 0, 200}));
        CHECK(is(pixels, at + 1, at, {0, 0, 255, 60}));
        CHECK(is(pixels, at + 2, at, {170, 0, 85, 180}));
        CHECK(is(pixels, at + 3, at, {85, 0, 170, 80}));
        CHECK(is(pixels, at, at + 1, {255, 0, 0, 200}));
    }
}

TEST(button_pictures_get_colored_letters_and_keep_the_alpha) {
    const std::vector<uint8_t> px = with_xbox_buttons(ButtonSheet::Flat, sheet_of(kGray));
    const auto pixel = [&](int x, int y) { return &px[(size_t(y) * kButtonSheetSize + x) * 4]; };
    const uint8_t *a = pixel(426, 137), *y = pixel(89, 165);
    CHECK(a[1] > a[0] && a[1] > a[2]);              // green top of the A
    CHECK(y[0] > 200 && y[1] > 150 && y[2] < 100);  // yellow stem of the Y
    CHECK(is(px, 10, 10, {132, 130, 132, 255}));
    bool opaque = true;
    for (size_t i = 3; i < px.size(); i += 4) opaque &= px[i] == 255;
    CHECK(opaque);
}

TEST(button_pictures_stay_in_their_places) {
    const std::vector<uint8_t> before = with_xbox_buttons(ButtonSheet::None, sheet_of(kGray));
    for (const ButtonSheet sheet : {ButtonSheet::Moving, ButtonSheet::MovingTrigger}) {
        const std::vector<uint8_t> after = with_xbox_buttons(sheet, sheet_of(kGray));
        const size_t row = size_t(kButtonSheetSize) * 4;
        CHECK(after != before);
        CHECK(std::equal(after.end() - row * 40, after.end(), before.end() - row * 40));
    }
}

TEST(button_pictures_other_textures_are_not_touched) {
    CHECK(button_sheet(sheet_of(kGray)) == ButtonSheet::None);
    CHECK(button_sheet({}) == ButtonSheet::None);
}
