#include "menu.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>

#include <imgui.h>
#include <imgui_impl_sdl3.h>
#include <imgui_impl_vulkan.h>

#include "core/log.h"

namespace sly4 {
namespace {

constexpr float kDesignHeight = 1080, kFontSize = 30;
constexpr const char *kQuestion = "Quit the game?", *kSaveQuestion = "Use this save?";

ImGuiStyle design() {
    ImGuiStyle s;
    ImGui::StyleColorsDark(&s);
    s.FontSizeBase = kFontSize;
    s.WindowPadding = {44, 34};
    s.FramePadding = {16, 10};
    s.ItemSpacing = {16, 18};
    s.CellPadding = {8, 9};
    s.WindowRounding = 14;
    s.PopupRounding = s.FrameRounding = 8;
    s.GrabRounding = 6;
    s.GrabMinSize = 24;
    s.WindowBorderSize = 2;
    const ImVec4 blue{0.10f, 0.20f, 0.42f, 1}, light{0.20f, 0.38f, 0.74f, 1}, gold{0.98f, 0.80f, 0.28f, 1};
    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg] = {0.03f, 0.06f, 0.15f, 0.96f};
    c[ImGuiCol_PopupBg] = {0.05f, 0.10f, 0.23f, 1};
    c[ImGuiCol_Border] = light;
    c[ImGuiCol_FrameBg] = c[ImGuiCol_Button] = c[ImGuiCol_Header] = blue;
    c[ImGuiCol_FrameBgHovered] = c[ImGuiCol_ButtonHovered] = c[ImGuiCol_HeaderHovered] = light;
    c[ImGuiCol_FrameBgActive] = c[ImGuiCol_ButtonActive] = c[ImGuiCol_HeaderActive] = light;
    c[ImGuiCol_ModalWindowDimBg] = {0, 0, 0, 0.55f};
    c[ImGuiCol_CheckMark] = c[ImGuiCol_SliderGrab] = c[ImGuiCol_SliderGrabActive] = c[ImGuiCol_NavCursor] = gold;
    return s;
}

struct Size {
    const char* name;
    double scale;
};
constexpr Size kSizes[] = {{"Fits the screen", 0}, {"1280 x 720", 1}, {"1920 x 1080", 1.5}, {"2560 x 1440", 2}, {"3840 x 2160", 3}};

}  // namespace

bool Menu::init(SDL_Window* window, VulkanContext& gpu) {
    window_ = window, gpu_ = &gpu;
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NoMouseCursorChange;
    const char* windows = std::getenv("WINDIR");
    const std::string font = std::string(windows ? windows : "C:/Windows") + "/Fonts/segoeui.ttf";
    std::error_code ec;
    if (!std::filesystem::exists(font, ec) || !io.Fonts->AddFontFromFileTTF(font.c_str())) io.Fonts->AddFontDefaultVector();

    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VK_API_VERSION_1_3;
    info.Instance = gpu.instance();
    info.PhysicalDevice = gpu.physical_device();
    info.Device = gpu.device();
    info.QueueFamily = gpu.queue_family();
    info.Queue = gpu.queue();
    info.DescriptorPoolSize = 64;
    info.MinImageCount = info.ImageCount = VulkanContext::kFramesInFlight;
    info.UseDynamicRendering = true;
    const VkFormat format = gpu.swapchain_format();
    info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    info.PipelineInfoMain.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR};
    info.PipelineInfoMain.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    info.PipelineInfoMain.PipelineRenderingCreateInfo.pColorAttachmentFormats = &format;
    const auto function = [](const char* name, void* instance) { return vk::instance_function(static_cast<VkInstance>(instance), name); };
    if (!ImGui_ImplSDL3_InitForVulkan(window) || !ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, function, gpu.instance()) ||
        !ImGui_ImplVulkan_Init(&info)) {
        SLY4_WARN("menu: cannot start, the settings are only in the file");
        window_ = nullptr;
        return false;
    }
    return true;
}

void Menu::shutdown() {
    if (!window_) return;
    gpu_->overlay = nullptr;
    vk::vkDeviceWaitIdle(gpu_->device());
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    window_ = nullptr;
}

void Menu::open() {
    if (!window_ || open_) return;
    open_ = appears_ = true;
    ImGui::GetIO().ClearEventsQueue();
    ImGui::GetIO().ClearInputKeys();
}

void Menu::close() {
    open_ = busy_ = false;
    appears_ = true;  // for a message that waits
}

void Menu::tell(const std::string& title, const std::string& text) {
    if (window_) notes_.push_back({title, text});
}

void Menu::show(const std::optional<Message>& message) {
    if (!window_ || (message ? message->number : 0) == (message_ ? message_->number : 0)) return;
    message_ = message;
    appear();
}

void Menu::show(const std::optional<SaveList>& saves) {
    if (!window_ || (saves ? saves->number : 0) == (saves_ ? saves_->number : 0)) return;
    saves_ = saves;
    appear();
}

void Menu::appear() {
    if (open_) return;
    appears_ = true;
    busy_ = false;
    ImGui::GetIO().ClearEventsQueue();
    ImGui::GetIO().ClearInputKeys();
}

void Menu::handle(const SDL_Event& ev) {
    if (takes_input()) ImGui_ImplSDL3_ProcessEvent(&ev);
}

void Menu::fit(float height) {
    if (height == height_ || height <= 0) return;
    height_ = height;
    const float size = std::max(height / kDesignHeight, 0.5f);
    ImGuiStyle s = design();
    s.ScaleAllSizes(size);
    s.FontScaleMain = size;
    ImGui::GetStyle() = s;
}

Menu::Change Menu::update(Settings& s) {
    Change change;
    if (gpu_) gpu_->overlay = nullptr;
    if (!is_visible()) return change;
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplSDL3_NewFrame();
    fit(ImGui::GetIO().DisplaySize.y);
    ImGui::NewFrame();
    if (open_)
        draw_menu(s, change);
    else if (message_)
        draw_message();
    else if (saves_)
        draw_saves();
    if (!notes_.empty()) draw_note();
    ImGui::Render();
    gpu_->overlay = [](VkCommandBuffer cmd) { ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), cmd); };
    return change;
}

void Menu::draw_note() {
    constexpr uint64_t kShown = 6000, kFades = 400;  // ms
    Note& note = notes_.front();
    const uint64_t now = SDL_GetTicks();
    if (!note.since) note.since = now;
    const uint64_t age = now - note.since;
    const float alpha = std::clamp(float(std::min(age, kShown - std::min(age, kShown))) / kFades, 0.0f, 1.0f);
    ImGui::SetNextWindowPos({ImGui::GetIO().DisplaySize.x / 2, 40 * ImGui::GetStyle().FontScaleMain}, ImGuiCond_Always, {0.5f, 0});
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::Begin("note", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_AlwaysAutoResize |
                                      ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav);
    ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark), "%s", note.title.c_str());
    ImGui::TextUnformatted(note.text.c_str());
    ImGui::End();
    ImGui::PopStyleVar();
    if (age >= kShown) notes_.pop_front();
}

void Menu::draw_message() {
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float unit = ImGui::GetStyle().FontScaleMain, width = 880 * unit;
    ImGui::GetBackgroundDrawList()->AddRectFilled({0, 0}, screen, IM_COL32(0, 0, 0, 130));
    ImGui::SetNextWindowPos({screen.x / 2, screen.y / 2}, ImGuiCond_Always, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({width, 0});
    if (appears_) ImGui::SetNextWindowFocus();
    ImGui::Begin("message", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PushTextWrapPos(0);
    ImGui::TextUnformatted(message_->text.c_str());
    ImGui::PopTextWrapPos();
    std::optional<bool> answer;
    const auto button = [&](const char* name, float size, bool yes, bool first) {
        if (ImGui::Button(name, {size, 0})) answer = yes;
        if (!appears_ || !first) return;
        ImGui::SetKeyboardFocusHere(-1);
        ImGui::SetNavCursorVisible(true);
    };
    if (message_->answers != Message::Answers::None) ImGui::Dummy({0, 4 * unit});
    const ImVec2 room = ImGui::GetContentRegionAvail();
    if (message_->answers == Message::Answers::Ok) button("OK", room.x, true, true);
    if (message_->answers == Message::Answers::YesNo) {
        const float half = (room.x - ImGui::GetStyle().ItemSpacing.x) / 2;
        button("Yes", half, true, !message_->starts_at_no);
        ImGui::SameLine();
        button("No", half, false, message_->starts_at_no);
    }
    ImGui::End();
    appears_ = false;
    if (answer) answer_message(message_->number, *answer);
}

void Menu::draw_saves() {
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const ImGuiStyle& style = ImGui::GetStyle();
    const float unit = style.FontScaleMain, line = ImGui::GetTextLineHeight(), gap = 10 * unit;
    const bool cancel = ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
    bool leave = cancel && !busy_ && !appears_;
    std::optional<size_t> choice;
    ImGui::GetBackgroundDrawList()->AddRectFilled({0, 0}, screen, IM_COL32(0, 0, 0, 130));
    ImGui::SetNextWindowPos({screen.x / 2, screen.y / 2}, ImGuiCond_Always, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({1100 * unit, 0});
    if (appears_) ImGui::SetNextWindowFocus();
    ImGui::Begin("saves", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PushFont(nullptr, kFontSize * 1.5f);
    ImGui::TextUnformatted(saves_->to_save ? "Save the game" : "Load a save");
    ImGui::PopFont();
    if (saves_->entries.empty()) ImGui::TextUnformatted("There is no save yet.");

    const auto lines = [](const SaveEntry& e) { return e.is_new ? 1 : 2 + std::count(e.detail.begin(), e.detail.end(), '\n'); };
    const auto height = [&](const SaveEntry& e) { return float(lines(e)) * line + 2 * gap; };
    float all = 0;
    for (const SaveEntry& e : saves_->entries) all += height(e) + style.ItemSpacing.y;
    if (all > 0) ImGui::BeginChild("list", {0, std::min(all, screen.y * 0.6f)}, ImGuiChildFlags_NavFlattened);
    for (size_t i = 0; i < saves_->entries.size(); ++i) {
        const SaveEntry& e = saves_->entries[i];
        ImGui::PushID(int(i));
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        if (ImGui::Button("##save", {width, height(e)})) {
            chosen_ = i;
            if (e.is_new)
                choice = i;
            else
                ImGui::OpenPopup(kSaveQuestion);
        }
        if (appears_ && i == saves_->focus) {
            ImGui::SetKeyboardFocusHere(-1);
            ImGui::SetNavCursorVisible(true);
            ImGui::SetScrollHereY();
        }
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 text{at.x + 2 * gap, at.y + gap};
        draw->AddText(text, ImGui::GetColorU32(ImGuiCol_Text), e.is_new ? "New save" : e.title.c_str());
        if (!e.is_new) {
            char when[32] = "";
            const std::time_t time = std::time_t(e.time);
            if (const std::tm* t = std::localtime(&time)) std::strftime(when, sizeof(when), "%d %b %Y, %H:%M", t);
            draw->AddText({at.x + width - 2 * gap - ImGui::CalcTextSize(when).x, text.y}, ImGui::GetColorU32(ImGuiCol_CheckMark), when);
            draw->AddText({text.x, text.y + line}, ImGui::GetColorU32(ImGuiCol_Text, 0.7f), e.detail.c_str());
        }
        if (chosen_ == i) {
            ImGui::SetNextWindowPos({screen.x / 2, screen.y / 2}, ImGuiCond_Always, {0.5f, 0.5f});
            if (ImGui::BeginPopupModal(kSaveQuestion, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar)) {
                ImGui::TextUnformatted(saves_->to_save ? "Replace this save?" : "Load this save?");
                ImGui::TextUnformatted(e.title.c_str());
                const float half = 340 * unit;
                if (ImGui::Button("Yes", {half, 0})) choice = i;
                ImGui::SetItemDefaultFocus();
                ImGui::SameLine();
                if (ImGui::Button("No", {half, 0}) || (cancel && !ImGui::IsWindowAppearing())) ImGui::CloseCurrentPopup();
                ImGui::EndPopup();
            }
        }
        ImGui::PopID();
    }
    if (all > 0) ImGui::EndChild();
    if (ImGui::Button("Back", {ImGui::GetContentRegionAvail().x, 0})) leave = true;
    if (appears_ && saves_->entries.empty()) {
        ImGui::SetKeyboardFocusHere(-1);
        ImGui::SetNavCursorVisible(true);
    }
    busy_ = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    appears_ = false;
    ImGui::End();
    if (choice || leave) answer_save_list(saves_->number, choice);
}

void Menu::draw_menu(Settings& s, Change& change) {
    const ImVec2 screen = ImGui::GetIO().DisplaySize;
    const float unit = ImGui::GetStyle().FontScaleMain;
    ImGui::GetBackgroundDrawList()->AddRectFilled({0, 0}, screen, IM_COL32(0, 0, 0, 130));

    const auto row = [&](const char* name) {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(name);
        ImGui::TableNextColumn();
        ImGui::SetNextItemWidth(-1);
    };
    const auto check = [&](const char* name, const char* key, bool& value) {
        row(name);
        ImGui::PushID(key);
        if (ImGui::Checkbox("##value", &value)) change = {key, true};
        ImGui::PopID();
    };

    ImGui::SetNextWindowPos({screen.x / 2, screen.y / 2}, ImGuiCond_Always, {0.5f, 0.5f});
    ImGui::SetNextWindowSize({880 * unit, 0});
    if (appears_) ImGui::SetNextWindowFocus();
    ImGui::Begin("menu", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::PushFont(nullptr, kFontSize * 1.5f);
    ImGui::TextUnformatted("Settings");
    ImGui::PopFont();
    bool leave = false;
    if (ImGui::BeginTable("settings", 2)) {
        ImGui::TableSetupColumn("name", ImGuiTableColumnFlags_WidthStretch, 1);
        ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 1.15f);
        check("Full screen", "fullscreen", s.fullscreen);
        row("Picture size");
        const Size* size = nullptr;
        for (const Size& one : kSizes)
            if (one.scale == s.scale) size = &one;
        if (ImGui::BeginCombo("##scale", size ? size->name : "From the settings file")) {
            for (const Size& one : kSizes) {
                if (ImGui::Selectable(one.name, &one == size) && &one != size) s.scale = one.scale, change = {"scale", true};
                if (&one == size) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        check("VSync", "vsync", s.vsync);
        row("Volume");
        constexpr int kStep = 5;
        int steps = s.volume / kStep;
        char text[16];
        std::snprintf(text, sizeof(text), "%d %%%%", s.volume);
        if (ImGui::SliderInt("##volume", &steps, 0, 100 / kStep, text, ImGuiSliderFlags_NoInput)) s.volume = steps * kStep, change = {"volume", false};
        if (ImGui::IsItemDeactivatedAfterEdit()) change = {"volume", true};
        check("Vibration", "vibration", s.vibration);
        row("Button pictures");
        constexpr const char* kNames[] = {"Like the controller", "PlayStation", "Xbox"};
        if (ImGui::BeginCombo("##buttons", kNames[int(s.buttons)])) {
            for (int i = 0; i < 3; ++i) {
                const bool now = i == int(s.buttons);
                if (ImGui::Selectable(kNames[i], now) && !now) s.buttons = ButtonNames(i), change = {"buttons", true};
                if (now) ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
        ImGui::EndTable();
    }
    ImGui::TextDisabled("A new picture size works from the next start.");
    ImGui::Dummy({0, 4 * unit});
    const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) / 2;
    if (ImGui::Button("Continue", {width, 0})) leave = true;
    if (appears_) {
        ImGui::SetKeyboardFocusHere(-1);
        ImGui::SetNavCursorVisible(true);
    }
    ImGui::SameLine();
    if (ImGui::Button("Quit the game", {width, 0})) ImGui::OpenPopup(kQuestion);

    const bool cancel = ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false);
    ImGui::SetNextWindowPos({screen.x / 2, screen.y / 2}, ImGuiCond_Always, {0.5f, 0.5f});
    if (ImGui::BeginPopupModal(kQuestion, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar)) {
        ImGui::TextUnformatted("Quit the game?\nWhat you did since the last automatic save is lost.");
        if (ImGui::Button("Back", {width, 0}) || (cancel && !ImGui::IsWindowAppearing())) ImGui::CloseCurrentPopup();
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Quit", {width, 0})) change.quit = true;
        ImGui::EndPopup();
    }
    if (cancel && !busy_ && !appears_) leave = true;
    busy_ = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) || ImGui::IsAnyItemActive();
    appears_ = false;
    ImGui::End();
    change.closed = leave;
}

}  // namespace sly4
