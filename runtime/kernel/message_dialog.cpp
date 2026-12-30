#include "kernel/message_dialog.h"

#include <chrono>
#include <cstdio>
#include <mutex>

#include "core/log.h"
#include "kernel/hle.h"
#include "kernel/kernel.h"

namespace sly4 {
namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t CELL_MSGDIALOG_ERROR_PARAM = 0x8002B301, CELL_MSGDIALOG_ERROR_DIALOG_NOT_OPENED = 0x8002B302;
constexpr uint32_t kButtons = 0x70, kYesNo = 0x10, kOk = 0x20, kStartsAtNo = 0x100;
enum Button : int32_t { None = -1, Yes = 1, No = 2 };  // "OK" counts as yes

struct Open {
    Message message;
    uint32_t function = 0, userdata = 0;
    std::optional<int32_t> button;            // the answer
    std::optional<Clock::time_point> closes;  // the game closes it itself then
};
std::mutex g_lock;
std::optional<Open> g_open;
uint64_t g_count = 0;

uint32_t a32(const PPUContext& c, int n) { return uint32_t(c.gpr[n]); }

uint32_t open(Message message, uint32_t function, uint32_t userdata) {
    std::lock_guard<std::mutex> g(g_lock);
    message.number = ++g_count;
    SLY4_INFO("message %llu: \"%s\"", static_cast<unsigned long long>(message.number), message.text.c_str());
    g_open = Open{std::move(message), function, userdata, {}, {}};
    return CELL_OK;
}

}  // namespace

std::optional<Message> open_message() {
    std::lock_guard<std::mutex> g(g_lock);
    if (!g_open || g_open->button) return {};
    return g_open->message;
}

void answer_message(uint64_t number, bool yes) {
    std::lock_guard<std::mutex> g(g_lock);
    if (!g_open || g_open->message.number != number || g_open->message.answers == Message::Answers::None) return;
    g_open->button = yes || g_open->message.answers == Message::Answers::Ok ? Yes : No;
}

void cellMsgDialogOpen2(PPUContext& c, GuestMemory& m) {
    const uint32_t type = a32(c, 3);
    if (!a32(c, 4)) {
        c.gpr[3] = CELL_MSGDIALOG_ERROR_PARAM;
        return;
    }
    Message message;
    message.text = m.read_cstring(a32(c, 4), 512);
    message.answers = (type & kButtons) == kYesNo ? Message::Answers::YesNo : (type & kButtons) == kOk ? Message::Answers::Ok : Message::Answers::None;
    message.starts_at_no = type & kStartsAtNo;
    c.gpr[3] = open(std::move(message), a32(c, 5), a32(c, 6));
}

void cellMsgDialogOpenErrorCode(PPUContext& c, GuestMemory&) {
    char text[64];
    std::snprintf(text, sizeof(text), "An error has occurred.\n(%08X)", a32(c, 3));
    Message message;
    message.text = text;
    message.answers = Message::Answers::Ok;
    c.gpr[3] = open(std::move(message), a32(c, 4), a32(c, 5));
}

void cellMsgDialogClose(PPUContext& c, GuestMemory&) {
    std::lock_guard<std::mutex> g(g_lock);
    if (g_open) g_open->closes = Clock::now() + std::chrono::milliseconds(int64_t(c.f(1)));
    c.gpr[3] = g_open ? CELL_OK : CELL_MSGDIALOG_ERROR_DIALOG_NOT_OPENED;
}

void cellMsgDialogAbort(PPUContext& c, GuestMemory&) {
    std::lock_guard<std::mutex> g(g_lock);
    c.gpr[3] = g_open ? CELL_OK : CELL_MSGDIALOG_ERROR_DIALOG_NOT_OPENED;
    g_open.reset();
}

void message_tick(PPUContext& c, GuestMemory& m) {
    Open done;
    {
        std::lock_guard<std::mutex> g(g_lock);
        if (!g_open) return;
        if (!g_open->button && g_open->closes && Clock::now() >= *g_open->closes) g_open->button = None;
        if (!g_open->button) return;
        done = std::move(*g_open);
        g_open.reset();
    }
    SLY4_INFO("message %llu: answer %d", static_cast<unsigned long long>(done.message.number), *done.button);
    if (!done.function) return;
    c.gpr[3] = uint64_t(int64_t(*done.button)), c.gpr[4] = done.userdata;
    call_guest(c, m, done.function);
}

}  // namespace sly4
