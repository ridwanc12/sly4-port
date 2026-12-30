#include "check.h"
#include "kernel/hle.h"
#include "kernel/message_dialog.h"

using namespace sly4;

namespace {

constexpr GuestAddr kText = 0x20000;

struct Game {
    GuestMemory mem;
    PPUContext c;
    Game() {
        CHECK(mem.reserve());
        CHECK(mem.commit(kText, 0x1000, Protection::ReadWrite));
        mem.copy_to(kText, "Load the game?", 15);
    }
    uint32_t open(uint32_t type) {
        c.gpr[3] = type, c.gpr[4] = kText, c.gpr[5] = c.gpr[6] = c.gpr[7] = 0;
        cellMsgDialogOpen2(c, mem);
        return uint32_t(c.gpr[3]);
    }
};

}  // namespace

TEST(message_waits_for_its_answer) {
    Game g;
    CHECK_EQ(g.open(0x195), 0u);  // yes and no, starts at no
    const auto message = open_message();
    CHECK(message && message->text == "Load the game?" && message->starts_at_no);
    CHECK(message->answers == Message::Answers::YesNo);
    message_tick(g.c, g.mem);
    CHECK(open_message().has_value());
    answer_message(message->number + 1, true);  // an answer for another message
    CHECK(open_message().has_value());
    answer_message(message->number, true);
    CHECK(!open_message());
    message_tick(g.c, g.mem);
    cellMsgDialogAbort(g.c, g.mem);
    CHECK(uint32_t(g.c.gpr[3]) != 0);  // it is gone
}

TEST(message_without_a_button_is_closed_by_the_game) {
    Game g;
    CHECK_EQ(g.open(0x85), 0u);
    const auto message = open_message();
    CHECK(message && message->answers == Message::Answers::None);
    answer_message(message->number, true);
    CHECK(open_message().has_value());
    g.c.set_f(1, 0);
    cellMsgDialogClose(g.c, g.mem);
    message_tick(g.c, g.mem);
    CHECK(!open_message());

    CHECK_EQ(g.open(0xA5), 0u);
    CHECK(open_message()->number != message->number && open_message()->answers == Message::Answers::Ok);
    cellMsgDialogAbort(g.c, g.mem);
    CHECK(!open_message());
}
