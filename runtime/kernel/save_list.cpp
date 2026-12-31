#include "kernel/save_list.h"

#include <condition_variable>
#include <mutex>
#include <utility>

namespace sly4 {
namespace {

std::mutex g_lock;
std::condition_variable g_answered;
std::optional<SaveList> g_open;
std::optional<size_t> g_choice;
uint64_t g_count = 0;
bool g_window = false;

}  // namespace

void set_save_list_window(bool there) {
    std::lock_guard<std::mutex> g(g_lock);
    g_window = there;
}

std::optional<SaveList> open_save_list() {
    std::lock_guard<std::mutex> g(g_lock);
    return g_open;
}

void answer_save_list(uint64_t number, std::optional<size_t> choice) {
    std::lock_guard<std::mutex> g(g_lock);
    if (!g_open || g_open->number != number || (choice && *choice >= g_open->entries.size())) return;
    g_choice = choice;
    g_open.reset();
    g_answered.notify_all();
}

std::optional<size_t> ask_save_list(SaveList list) {
    std::unique_lock<std::mutex> l(g_lock);
    if (list.focus >= list.entries.size()) list.focus = 0;
    if (!g_window) return list.entries.empty() ? std::nullopt : std::optional(list.focus);
    const uint64_t number = list.number = ++g_count;
    g_open = std::move(list);
    g_answered.wait(l, [&] { return !g_open || g_open->number != number; });
    return g_choice;
}

}  // namespace sly4
