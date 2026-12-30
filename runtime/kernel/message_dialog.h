// The messages of the system that the game opens with cellMsgDialog: a text with "OK", with "Yes" and "No", or without a button.
// The program shows them and gives the answer, and the game hears it in cellSysutilCheckCallback.
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "cpu/ppu_context.h"
#include "memory/guest_memory.h"

namespace sly4 {

struct Message {
    enum class Answers { None, Ok, YesNo };
    uint64_t number = 0;  // a new one for each message
    std::string text;
    Answers answers = Answers::None;
    bool starts_at_no = false;
};
// Any thread.
std::optional<Message> open_message();
void answer_message(uint64_t number, bool yes);

void cellMsgDialogOpen2(PPUContext& c, GuestMemory& m);
void cellMsgDialogOpenErrorCode(PPUContext& c, GuestMemory& m);
void cellMsgDialogClose(PPUContext& c, GuestMemory& m);
void cellMsgDialogAbort(PPUContext& c, GuestMemory& m);
// Gives the answer to the function of the game that waits for it.
void message_tick(PPUContext& c, GuestMemory& m);

}  // namespace sly4
