#include <imgui.h>
#include <reshade.hpp>
#include <hook/common.hpp>
#include <present/session.hpp>
#include "config.hpp"
#include "language.hpp"
#include "steam.hpp"
#include <format>
#include <algorithm>
#include <cmath>
#include <sstream>
#include <stdexcept>
namespace lsfg {
namespace {
std::atomic<std::shared_ptr<const Settings>> current;
std::atomic<bool> registered{};
TestOptions options;
struct Action {
    double at;
    std::string name, value;
};
std::vector<Action> actions;
size_t cursor;
ULONGLONG start;
unsigned focus;
std::string file_version(const std::filesystem::path& path) {
    DWORD bytes = GetFileVersionInfoSizeW(path.c_str(), nullptr);
    std::vector<BYTE> data(bytes);
    VS_FIXEDFILEINFO* info{};
    UINT size{};
    if (!bytes || !GetFileVersionInfoW(path.c_str(), 0, bytes, data.data()) ||
        !VerQueryValueW(data.data(), L"\\", reinterpret_cast<void**>(&info), &size) || size < sizeof(*info))
        return "-";
    return std::format("{}.{}.{}.{}", HIWORD(info->dwFileVersionMS), LOWORD(info->dwFileVersionMS),
                       HIWORD(info->dwFileVersionLS), LOWORD(info->dwFileVersionLS));
}
// Resolve once at registration. A local copy pins a version even after Steam updates.
std::shared_ptr<Settings> load(HMODULE addon) {
    std::wstring file(32768, L'\0');
    const auto n = addon ? GetModuleFileNameW(addon, file.data(), static_cast<DWORD>(file.size())) : 0;
    // Never turn an unknown or truncated module name into a relative path.
    if (!n || n >= file.size()) throw std::runtime_error("Cannot locate the add-on");
    file.resize(n);
    const auto local = std::filesystem::path(file).replace_filename(L"Lossless.dll");
    if (!local.is_absolute()) throw std::runtime_error("Missing add-on directory");
    auto path = local;
    std::error_code ec;
    if (!(testing && testing->no_steam) && !std::filesystem::exists(local, ec) && !ec) {
        if (auto installed = steam::installed_dll(); !installed.empty()) path = std::move(installed);
    }
    const auto utf = path.u8string();
    auto result = std::make_shared<Settings>();
    result->path.assign(utf.begin(), utf.end());
    result->version = file_version(path);
    auto pack = std::make_shared<ShaderPack>();
    result->status = pack->load(path);
    if (result->status) {
        result->pack = pack;
        reshade::log::message(reshade::log::level::info, path == local ? "Lossless.dll from add-on directory"
                                                                       : "Lossless.dll from Steam installation");
    } else
        report(result->status.reason, result->status.hr);
    return result;
}
std::string stored(const char* group, const char* key) {
    char value[4096]{};
    size_t size = sizeof(value);
    reshade::get_config_value(nullptr, group, key, value, &size);
    return value;
}
void update(const Config& cfg, bool save) {
    const auto old = current.load();
    if (!old) return; // unloaded in the meantime
    auto next = std::make_shared<Settings>(*old);
    static_cast<Config&>(*next) = cfg;
    current.store(next);
    if (save)
        for (const auto& [key, value] : cfg.values())
            reshade::set_config_value(nullptr, "LSFG", key.c_str(), value.c_str());
}
void init_tests() {
    wchar_t path[4096]{};
    if (auto n = GetEnvironmentVariableW(L"LSFG_RESHADE_TRACE", path, 4096); n && n < 4096) {
        testing = &options;
        options.trace = path;
    }
    char buf[4096]{};
    auto n = GetEnvironmentVariableA("LSFG_RESHADE_TEST", buf, 4096);
    if (!n || n >= 4096) return;
    testing = &options;
    std::istringstream stream(buf);
    std::string action;
    actions.clear();
    cursor = 0;
    start = 0;
    focus = 0;
    while (std::getline(stream, action, ';')) {
        if (action == "keyed")
            options.keyed = true;
        else if (action == "debug")
            options.debug = true;
        else if (action == "fail_create")
            options.fail_create = true;
        else if (action == "fail_overlay")
            options.fail_overlay = true;
        else if (action == "no_steam")
            options.no_steam = true;
        else if (action == "mode")
            options.mode = true;
        else if (action == "panel")
            options.panel = true;
        else if (auto p = action.find(':'); p != action.npos) {
            auto name = action.substr(p + 1);
            auto eq = name.find('=');
            actions.push_back(
                {std::stod(action.substr(0, p)), name.substr(0, eq), eq == name.npos ? "" : name.substr(eq + 1)});
        }
    }
}
void focus_panel(reshade::api::effect_runtime* runtime) noexcept {
    if (testing->panel && focus < 12) {
        runtime->open_overlay(true, reshade::api::input_source::keyboard);
        if (++focus > 2) ImGui::SetWindowFocus("LSFG");
    }
}
using Runtime = reshade::api::effect_runtime;
std::atomic<unsigned> blocked_key{};
unsigned modifiers(Runtime* runtime) {
    return unsigned(runtime->is_key_down(VK_CONTROL)) | (runtime->is_key_down(VK_SHIFT) << 1) |
           (runtime->is_key_down(VK_MENU) << 2);
}
void on_present(Runtime* runtime) noexcept try {
    if (auto key = blocked_key.load()) {
        if (!runtime->is_key_down(key)) blocked_key.compare_exchange_strong(key, 0);
        return;
    }
    auto cfg = settings();
    if (cfg && cfg->key && runtime->is_key_pressed(cfg->key) && modifiers(runtime) == cfg->modifiers) {
        Config changed = *cfg;
        changed.enabled = !cfg->enabled;
        update(changed, true);
    }
} catch (...) {
    report("Toggle key failed", E_FAIL);
}
} // namespace
std::shared_ptr<const Settings> settings() noexcept {
    return current.load();
}
void report(const char* reason, HRESULT hr) noexcept {
    // A failure that repeats with every frame is logged once.
    const bool repeated = stats.reason.exchange(reason) == reason;
    if (!registered || (repeated && FAILED(hr))) return;
    char message[512]{};
    sprintf_s(message, "LSFG %s (0x%08X)", reason, static_cast<unsigned>(hr));
    reshade::log::message(FAILED(hr) ? reshade::log::level::error : reshade::log::level::info, message);
}
void test_tick() noexcept try {
    if (cursor >= actions.size()) return;
    if (!start) start = GetTickCount64();
    while (cursor < actions.size() && GetTickCount64() - start >= actions[cursor].at * 1000) {
        auto& action = actions[cursor++];
        if (action.name == "fail_device")
            ++options.remove;
        else if (action.name == "panel")
            options.panel = true;
        else {
            Config cfg = *settings();
            if (cfg.parse(action.name, action.value)) update(cfg, false);
        }
    }
} catch (...) {
    report("Test action failed", E_FAIL);
}
namespace {
void status_line(const Settings& cfg, bool enabled, Language tr) {
    const ImVec4 yellow{1, .82f, .3f, 1};
    const std::string_view reason = stats.reason.load(), color = stats.color.load();
    ImGui::PushTextWrapPos();
    if (!cfg.pack) {
        ImGui::TextColored({1, .38f, .35f, 1}, "%s", tr.status(cfg.status.reason).c_str());
        ImGui::TextUnformatted(cfg.path.c_str());
    } else if (stats.presentation == Presentation::None)
        ImGui::TextColored(yellow, "%s", tr.status(reason).c_str());
    else if (!enabled)
        ImGui::TextColored({.72f, .72f, .72f, 1}, "%s", tr("已关闭，显示游戏原画面", "Off, showing original frames"));
    else if (stats.generating)
        ImGui::TextColored({.35f, .92f, .48f, 1}, tr("正在生成 %.1f → %.1f FPS", "Generating %.1f -> %.1f FPS"),
                           stats.base.load(), stats.output.load());
    else if (!cfg.adaptive && cfg.multiplier <= 1)
        ImGui::TextColored(yellow, "%s", tr("倍率为 1，没有生成帧", "The multiplier is 1, so no frames are generated"));
    else if (!cfg.hdr && (color.starts_with("HDR") || color.starts_with("scRGB")))
        ImGui::TextColored(yellow, "%s", tr("HDR 画面直接输出，没有生成帧", "HDR passes through without generation"));
    else
        ImGui::TextColored(yellow, "%s", reason.starts_with("Active") ? tr("正在准备…", "Preparing...")
                                                                     : tr.status(reason).c_str());
    ImGui::PopTextWrapPos();
}
void hint(const char* text) {
    ImGui::SetItemTooltip("%s", text);
}
std::string key_name(unsigned key) {
    if (key >= VK_F1 && key <= VK_F24) return std::format("F{}", key - VK_F1 + 1);
    UINT scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
    bool extended = (scan >> 8) == 0xe0;
    // Windows maps the navigation keys to the numeric pad, Pause to Ctrl and
    // the media keys to letters.
    if ((key >= VK_PRIOR && key <= VK_DOWN) || key == VK_INSERT || key == VK_DELETE || key == VK_NUMLOCK)
        extended = true;
    else if (key == VK_PAUSE)
        scan = 0x45;
    else if (key == VK_SNAPSHOT) {
        scan = 0x37;
        extended = true;
    } else if (key >= VK_BROWSER_BACK && key <= VK_LAUNCH_APP2)
        scan = 0;
    wchar_t wide[128]{};
    char utf8[512]{};
    if (GetKeyNameTextW((scan & 0xff) << 16 | extended << 24, wide, 128) &&
        WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, 512, nullptr, nullptr))
        return utf8;
    return std::format("VK {:02X}", key);
}
std::string shortcut_name(const Config& c, Language tr) {
    if (!c.key) return tr("未设置", "Unassigned");
    std::string name;
    if (c.modifiers & 1) name += "Ctrl + ";
    if (c.modifiers & 2) name += "Shift + ";
    if (c.modifiers & 4) name += "Alt + ";
    return name + key_name(c.key);
}
bool shortcut(Runtime* runtime, Config& c, Language tr) {
    static thread_local Runtime* listening{};
    static thread_local int frame{};
    if (listening != runtime || ImGui::GetFrameCount() != frame + 1) listening = nullptr;
    frame = ImGui::GetFrameCount();
    std::string label = listening ? tr("请按键…", "Press a key...") : shortcut_name(c, tr);
    label += "###ToggleKey";
    bool clicked = ImGui::Button(label.c_str(), {ImGui::CalcItemWidth(), 0});
    hint(tr("点击后按下组合键，随时开关帧生成。建议避开游戏按键，Esc 取消，Backspace 清除。",
            "Click and press an unused shortcut to toggle generation. Esc cancels, Backspace clears."));
    ImGui::SameLine();
    ImGui::TextUnformatted(tr("开关快捷键", "Toggle shortcut"));
    if (clicked) {
        listening = runtime;
        return false;
    }
    if (!listening) return false;
    auto key = runtime->last_key_pressed();
    // ReShade reports the lowest virtual key when a chord arrives in one frame.
    auto modifier = [](unsigned vk) {
        return (vk >= VK_SHIFT && vk <= VK_MENU) || (vk >= VK_LSHIFT && vk <= VK_RMENU) ||
               vk == VK_LWIN || vk == VK_RWIN;
    };
    if (!key) return false;
    if (modifier(key)) {
        while (++key < 256 && (modifier(key) || !runtime->is_key_pressed(key))) {}
        if (key == 256) return false;
    }
    listening = nullptr;
    blocked_key = key;
    if (key == VK_ESCAPE) return false;
    c.key = key == VK_BACK ? 0 : key;
    c.modifiers = c.key ? modifiers(runtime) : 0;
    return true;
}
bool rate_input(Config& c, Language tr) {
    double& value = c.adaptive ? c.target : c.multiplier;
    double input = value;
    ImGui::PushItemFlag(ImGuiItemFlags_LiveEditOnInputScalar, false);
    bool changed = c.adaptive ? ImGui::InputDouble(tr("目标帧率", "Target FPS"), &input, 10, 1, "%.0f")
                              : ImGui::InputDouble(tr("倍率", "Multiplier"), &input, 1, .1, "%.3f");
    ImGui::PopItemFlag();
    hint(c.adaptive ? tr("建议设为显示器刷新率（10–1000 FPS）。每次调整 10，按住 Ctrl 调整 1。",
                         "Aim for your refresh rate (10 to 1000 FPS). Step by 10, or by 1 with Ctrl.")
                    : tr("输出帧率为基础帧率的 1–20 倍，建议从 2 倍开始。每次调整 1，按住 Ctrl 调整 0.1。",
                         "Start at 2 times base FPS (1 to 20). Step by 1, or by 0.1 with Ctrl."));
    if (!changed || !std::isfinite(input)) return false;
    value = c.adaptive ? std::clamp(input, 10., 1000.) : std::round(std::clamp(input, 1., 20.) * 1000) / 1000;
    return true;
}
bool common_settings(Runtime* runtime, Config& c, const Settings& cfg, Language tr) {
    bool dirty = ImGui::Checkbox(tr("启用帧生成", "Enable frame generation"), &c.enabled);
    hint(tr("在游戏原帧之间生成新帧。建议开启，想对比原画面时可暂时关闭。",
            "Generate frames between game frames. Leave on, or disable to compare with the original."));
    status_line(cfg, c.enabled, tr);
    int algo = int(c.algorithm);
    dirty |= ImGui::Combo(tr("算法", "Algorithm"), &algo,
                          tr("LSFG 4\0LSFG 3.1 均衡\0LSFG 3.1 性能\0", "LSFG 4\0LSFG 3.1 Balanced\0LSFG 3.1 Performance\0"));
    hint(tr("建议先用 4。如果光流分辨率过低，可试试 3.1。",
            "Start with 4. Try 3.1 if the flow resolution is too low for 4."));
    c.algorithm = Algorithm(algo);
    int mode = c.adaptive;
    dirty |= ImGui::Combo(tr("模式", "Mode"), &mode, tr("固定倍率\0自适应\0", "Fixed\0Adaptive\0"));
    hint(tr("基础帧率稳定时建议用固定倍率。希望输出接近指定帧率时选自适应。",
            "Use Fixed for steady base FPS. Choose Adaptive to aim for a specific output rate."));
    c.adaptive = mode == 1;
    if (c.adaptive) {
        bool automatic = !c.target;
        if (ImGui::Checkbox(tr("跟随刷新率", "Match display refresh"), &automatic)) {
            c.target = automatic ? 0 : 144;
            dirty = true;
        }
        hint(tr("自动将显示器刷新率作为目标帧率。建议开启，需要自定义目标时关闭。",
                "Use the display refresh rate as the target. Leave on unless you need a custom rate."));
    }
    if (!c.adaptive || c.target) dirty |= rate_input(c, tr);
    bool automatic = !c.scale;
    if (ImGui::Checkbox(tr("自动光流比例", "Automatic flow scale"), &automatic)) {
        c.scale = automatic ? 0 : 100;
        dirty = true;
    }
    hint(tr("自动选择光流分辨率，高度尽量接近 1080 像素。建议开启，需手动调整时关闭。",
            "Aim for a flow height near 1080 pixels. Leave on unless adjusting the scale manually."));
    if (c.scale) {
        dirty |= ImGui::SliderInt(tr("光流比例", "Flow scale"), &c.scale, 25, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp);
        hint(tr("控制估算运动时使用的分辨率。建议从 100% 开始，GPU 耗时过高时可调低。",
                "Set the resolution for motion estimation. Start at 100% and lower it if GPU time is high."));
    }
    dirty |= ImGui::Checkbox(tr("界面检测", "UI detection"), &c.ui);
    hint(tr("识别游戏界面元素。建议开启，若界面显示异常可关闭对比。",
            "Detect game UI elements. Leave on, or switch off to compare if the UI looks distorted."));
    dirty |= shortcut(runtime, c, tr);
    return dirty;
}
bool advanced_settings(Config& c, Language tr) {
    constexpr Presentation choices[]{Presentation::Takeover, Presentation::Overlay, Presentation::None};
    int mode = c.presentation == choices[0] ? 0 : c.presentation == choices[1] ? 1 : 2;
    bool dirty = ImGui::Combo(tr("输出方式（重启游戏生效）", "Output (restart game)"), &mode,
                              tr("接管窗口（延迟最低）\0叠加层（兼容性更好）\0不处理\0",
                                 "Takeover (lowest latency)\0Overlay (better compatibility)\0None\0"));
    hint(tr("建议接管游戏窗口。若显示异常可改用叠加层覆盖原画面，不处理则由游戏自行输出。",
            "Start with Takeover. Use Overlay over the game if needed, or None for the original output."));
    c.presentation = choices[mode];
    int sync = c.sync + 1;
    dirty |= ImGui::Combo(tr("同步", "Sync"), &sync, tr("关闭\0默认\0垂直同步 1\0垂直同步 2\0垂直同步 3\0垂直同步 4\0",
                                                        "Off\0Default\0VSync 1\0VSync 2\0VSync 3\0VSync 4\0"));
    hint(tr("建议关闭，支持可变刷新率。若有撕裂可试垂直同步，数字表示每帧间隔的刷新次数。",
            "Use Off for variable refresh. For tearing, try VSync with the chosen refresh intervals per frame."));
    c.sync = sync - 1;
    bool automatic = c.limit < 0;
    if (ImGui::Checkbox(tr("自动限帧", "Auto frame limit"), &automatic)) {
        c.limit = automatic ? -1 : 0;
        dirty = true;
    }
    hint(tr("限制基础帧率，让输出不超过显示器刷新率。一般不用开，输出帧率高于刷新率时可开启。",
            "Limit game FPS so that the output stays within the refresh rate. Turn on if the output would exceed it."));
    if (!automatic) {
        float limit = float(c.limit);
        if (ImGui::SliderFloat(tr("基础帧率上限", "Base FPS limit"), &limit, 0, 1000,
                               c.limit ? "%.0f" : tr("不限", "Unlimited"), ImGuiSliderFlags_AlwaysClamp)) {
            c.limit = std::round(limit);
            dirty = true;
        }
        hint(tr("限制插帧前的游戏帧率，0 为不限。游戏开启垂直同步时，仍不会超过刷新率。",
                "Cap FPS before generation, 0 for no limit. VSync in the game still keeps it within the refresh rate."));
    }
    dirty |= ImGui::Checkbox(tr("HDR 自动识别", "Auto HDR detection"), &c.hdr);
    hint(tr("建议开启以处理 HDR 画面。若色彩异常，关闭后 HDR 画面将直接输出，不插帧。",
            "Leave on for HDR generation. If colors look wrong, turn off to pass HDR through without generation."));
    dirty |= ImGui::SliderInt(tr("最大帧延迟", "Max frame latency"), &c.latency, 1, 15, "%d", ImGuiSliderFlags_AlwaysClamp);
    hint(tr("限制输出交换链中排队的帧数。建议设为 3，使用垂直同步时可尝试调低。",
            "Limit frames queued for display. Start at 3 and try a lower value with VSync."));
    dirty |= ImGui::SliderInt(tr("待处理帧", "Queue target"), &c.queue, 0, 2, "%d", ImGuiSliderFlags_AlwaysClamp);
    hint(tr("默认 0，等引擎开始处理当前帧再继续。如果基础帧率下降，可试 1。",
            "At the default of 0, wait for the engine to start processing each frame. Try 1 if base FPS drops."));
    dirty |= ImGui::SliderInt(tr("GPU 排队帧", "GPU queue"), &c.gpu_queue, 0, 3, "%d", ImGuiSliderFlags_AlwaysClamp);
    hint(tr("默认 0，按 GPU 预计空闲时间安排下一帧，降低满载延迟。设为 1 可能提高基础帧率。",
            "The default of 0 times the next frame for GPU availability to reduce latency under load. Try 1 for higher base FPS."));
    dirty |= ImGui::Checkbox(tr("升级 D3D9Ex（重启游戏生效）", "Upgrade to D3D9Ex (restart game)"), &c.upgrade);
    hint(tr("D3D9 游戏需要升级到 D3D9Ex 才能共享纹理。建议开启，遇到兼容性问题时关闭。",
            "D3D9 needs D3D9Ex for texture sharing. Leave on unless it causes compatibility issues."));
    if (c.algorithm != Algorithm::Lsfg4) {
        dirty |= ImGui::SliderFloat(tr("界面阈值", "UI threshold"), &c.threshold, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        hint(tr("调整 3.1 的界面检测阈值。建议保留 0.5，仅在界面识别不准时微调。",
                "Adjust UI detection in 3.1. Keep 0.5 unless UI elements are misidentified."));
    }
    if (ImGui::Button(tr("恢复默认", "Restore defaults"))) {
        Config defaults;
        defaults.key = c.key;
        defaults.modifiers = c.modifiers;
        c = defaults;
        dirty = true;
    }
    hint(tr("设置不合适时恢复推荐值，保留开关快捷键。",
            "Restore recommended settings while keeping the toggle shortcut."));
    return dirty;
}
void details(const Settings& cfg, Language tr) {
    const auto used = stats.presentation.load();
    const double limit = stats.limit;
    ImGui::Text("%s   %s   %s", stats.api.load(),
                used == Presentation::Takeover  ? tr("接管窗口", "Takeover")
                : used == Presentation::Overlay ? tr("叠加层", "Overlay")
                                                : tr("未启用", "Inactive"),
                stats.color.load());
    ImGui::Text(tr("基础 %.1f   输出 %.1f FPS   限帧 %s", "Base %.1f   Output %.1f FPS   Limit %s"), stats.base.load(),
                stats.output.load(), limit ? std::format("{:.1f}", limit).c_str() : tr("无", "none"));
    ImGui::Text(tr("插帧延迟 %.2f ms   GPU %.2f ms   丢帧 %u", "Offset %.2f ms   GPU %.2f ms   Drops %u"),
                stats.offset.load(), stats.gpu.load(), stats.dropped.load());
    hint(tr("插帧延迟表示引擎计划的显示偏移，未计入游戏渲染、上游排队和等待显示的时间。",
            "Offset is the engine's planned delay. It excludes game rendering, upstream queues and waiting for display."));
    ImGui::TextWrapped("DLL %s   %s", cfg.version.c_str(), cfg.path.c_str());
    ImGui::TextWrapped(tr("最近消息  %s", "Last message  %s"), tr.status(stats.reason.load()).c_str());
}
bool section(const char* name) {
    if (testing && testing->panel) ImGui::SetNextItemOpen(true, ImGuiCond_Once);
    return ImGui::CollapsingHeader(name);
}
} // namespace
void show_settings(Runtime* runtime) noexcept try {
    auto cfg = settings();
    if (!cfg) return;
    Config c = *cfg;
    const auto tr = language();
    ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x * .55f);
    bool dirty = common_settings(runtime, c, *cfg, tr);
    if (section(tr("高级", "Advanced"))) dirty |= advanced_settings(c, tr);
    ImGui::PopItemWidth();
    if (dirty) update(c, true);
    if (section(tr("详细信息", "Details"))) details(*cfg, tr);
} catch (...) {
    report("Settings panel failed", E_FAIL);
}
extern "C" __declspec(dllexport) const char* DESCRIPTION = ""; // shown in ReShade's list of add-ons
extern "C" __declspec(dllexport) bool AddonInit(HMODULE addon, HMODULE host) noexcept try {
    HMODULE pinned{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(addon), &pinned))
        return false;
    // ReShade reads the description while it registers the add-on. To find out the language
    // before that, its API needs both handles.
    reshade::internal::get_current_module_handle(addon);
    if (!reshade::internal::get_reshade_module_handle(host)) return false;
    DESCRIPTION = language(stored("OVERLAY", "Language"))("使用你自己的 Lossless Scaling 生成帧",
                                                          "Frame generation using your own copy of Lossless Scaling");
    if (!reshade::register_addon(addon, host)) return false;
    registered = true;
    init_tests();
    const auto initial = load(addon);
    for (const auto& [key, unused] : initial->values())
        if (const auto value = stored("LSFG", key.c_str()); !value.empty() && !initial->parse(key, value))
            reshade::log::message(reshade::log::level::warning, ("Invalid LSFG setting: " + key).c_str());
    current.store(initial);
    for (auto* backend = BackendInit::first; backend; backend = backend->next)
        backend->init();
    reshade::register_overlay("LSFG", show_settings);
    reshade::register_event<reshade::addon_event::reshade_present>(on_present);
    // ReShade builds an ImGui frame on every present while anyone listens to
    // this event, even with the overlay closed. Keep it out of normal use.
    if (testing && testing->panel) reshade::register_event<reshade::addon_event::reshade_overlay>(focus_panel);
    return true;
} catch (...) {
    if (registered.exchange(false)) reshade::unregister_addon(addon);
    return false;
}
extern "C" __declspec(dllexport) void AddonUninit(HMODULE addon, HMODULE) noexcept {
    if (registered.exchange(false)) {
        if (testing) {
            for (size_t i = 0; i < cursor; ++i) {
                char line[256]{};
                _snprintf_s(line, sizeof(line), _TRUNCATE, "Test action %s=%s", actions[i].name.c_str(),
                            actions[i].value.c_str());
                reshade::log::message(reshade::log::level::info, line);
            }
        }
        current.store(nullptr);
        Session::unload();
        reshade::unregister_addon(addon);
    }
}
} // namespace lsfg
