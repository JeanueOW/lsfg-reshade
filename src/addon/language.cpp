#include "language.hpp"
#include <windows.h>
#include <format>
#include <utility>
namespace lsfg {
namespace {
constexpr std::pair<std::string_view, std::string_view> translations[] = {
    {"Active", "已接管窗口"},
    {"Active (keyed mutex)", "已接管窗口（键控互斥体同步）"},
    {"Active (overlay)", "已启用叠加层"},
    {"Waiting for a swap chain", "正在等待交换链"},
    {"Disabled in the settings", "已在设置中关闭"},
    {"Engine recovered after device loss", "设备移除后已恢复"},
    {"Recovery exhausted, passthrough", "重建失败，正在直通"},
    // Lossless.dll
    {"Lossless.dll not found. Install Lossless Scaling via Steam or copy the DLL next to the add-on, then restart",
     "找不到 Lossless.dll，请通过 Steam 安装 Lossless Scaling，或把 DLL 放在插件旁，然后重启游戏"},
    {"Lossless.dll is not a valid DLL file", "Lossless.dll 不是有效的 DLL 文件"},
    {"Lossless.dll lacks LSFG shaders", "Lossless.dll 里没有 LSFG 着色器"},
    {"Unknown shaders in Lossless.dll. This add-on may need an update",
     "Lossless.dll 的着色器与本插件不匹配，可能需要更新插件"},
    {"Cannot read Lossless.dll", "无法读取 Lossless.dll"},
    // Windows and output
    {"Software adapter", "软件适配器不支持接管"},
    {"Adapter not found", "找不到游戏使用的显卡"},
    {"Windows 10 1703 required", "需要 Windows 10 1703 或更高版本"},
    {"Shared fences unsupported", "显卡驱动不支持共享栅栏"},
    {"Protected content", "受保护的内容"},
    {"Invalid or small window", "窗口无效或客户区太小"},
    {"Child window does not cover its parent", "子窗口未覆盖整个客户区"},
    {"Borderless full screen failed", "无法切换到无边框全屏"},
    {"Output creation unavailable", "无法创建输出交换链"},
    {"Output swap chain creation failed", "输出交换链创建失败"},
    {"Output Present failed", "输出呈现失败"},
    {"Output resize failed", "输出交换链调整尺寸失败"},
    {"Output color space unsupported", "无法设置输出色彩空间"},
    {"Output metadata unsupported", "无法设置 HDR 元数据"},
    {"Overlay creation failed", "叠加层创建失败"},
    {"Overlay update failed", "叠加层更新失败"},
    {"Graphics device removed", "显卡设备已移除"},
    {"Engine device creation failed", "引擎设备创建失败"},
    {"Engine execution failed", "引擎运行出错"},
    {"Session initialization failed", "引擎启动失败"},
    {"LSFG4 flow resolution too small", "光流分辨率太小，请提高光流比例"},
    {"LSFG3 flow resolution exceeds D3D11 limits", "光流分辨率太大，请降低光流比例"},
    // Direct3D
    {"DXGI hook installation failed", "无法挂接 DXGI"},
    {"Unsupported capture device", "不支持此图形设备"},
    {"Shadow window creation failed", "影子窗口创建失败"},
    {"Shadow swap chain creation failed", "影子交换链创建失败"},
    {"Swap chain takeover failed", "交换链接管失败"},
    {"Back buffer capture failed", "后备缓冲截取失败"},
    {"D3D9 hook installation failed", "无法挂接 D3D9"},
    {"D3D9Ex required for shared textures", "需要 D3D9Ex，请开启升级选项后重启游戏"},
    {"D3D9 capture initialization failed", "D3D9 画面截取失败"},
    {"D3D9 back buffer capture failed", "D3D9 画面截取失败"},
    {"Unsupported D3D9 swap chain", "不支持此 D3D9 交换链"},
    // OpenGL
    {"OpenGL hook installation failed", "无法挂接 OpenGL"},
    {"OpenGL double buffering required", "OpenGL 需要双缓冲"},
    {"OpenGL framebuffer blit unavailable", "需要 OpenGL 3.0 或更高版本"},
    {"OpenGL adapter LUID unavailable", "无法识别 OpenGL 使用的显卡"},
    {"OpenGL capture entry points unavailable", "OpenGL 驱动缺少共享纹理扩展"},
    {"GL_EXT_memory_object_win32 unavailable", "OpenGL 驱动缺少共享纹理扩展"},
    {"GL_EXT_semaphore_win32 unavailable", "OpenGL 驱动缺少共享栅栏扩展"},
    {"Unsupported OpenGL framebuffer format", "不支持此 OpenGL 帧缓冲格式"},
    {"OpenGL framebuffer query failed", "OpenGL 画面截取失败"},
    {"OpenGL capture initialization failed", "OpenGL 画面截取失败"},
    {"OpenGL frame import or copy failed", "OpenGL 画面截取失败"},
    // Vulkan
    {"Vulkan ICD enumeration failed", "无法挂接 Vulkan 驱动"},
    {"Vulkan ICD hook installation failed", "无法挂接 Vulkan 驱动"},
    {"Vulkan ICD hook activation failed", "无法挂接 Vulkan 驱动"},
    {"Vulkan interop device creation failed, retrying unmodified", "Vulkan 设备不支持共享扩展，未接管"},
    {"Vulkan shared texture or fence import failed", "Vulkan 无法导入共享纹理"},
    {"Vulkan shadow window creation failed", "影子窗口创建失败"},
    {"Vulkan shadow surface creation failed", "影子交换链创建失败"},
    {"Vulkan shadow swap chain creation failed", "影子交换链创建失败"},
    {"Vulkan shadow swap chain setup failed", "影子交换链创建失败"},
    {"Vulkan swap chain takeover failed", "交换链接管失败"},
    {"Vulkan back buffer capture failed", "Vulkan 画面截取失败"}};
} // namespace
std::string Language::status(std::string_view reason) const {
    if (!zh) return std::string(reason);
    for (const auto& [en, cn] : translations)
        if (reason == en) return std::string(cn);
    // The rest only matters to someone who reads the source.
    return std::format("内部错误：{}", reason);
}
Language language(std::string_view chosen) noexcept {
    if (!chosen.empty()) return {chosen.starts_with("zh")};
    wchar_t names[512]{};
    ULONG count = 0, size = 512;
    return {GetThreadPreferredUILanguages(MUI_LANGUAGE_NAME | MUI_UI_FALLBACK, &count, names, &size) &&
            std::wstring_view(names).starts_with(L"zh")};
}
} // namespace lsfg
