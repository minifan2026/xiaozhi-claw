// agent_ui.h —— UI 回显中枢
//
// 三件事：
// 1. 回显：把 Lua/agent 的输出写到小智原生 UI 上（状态栏、聊天气泡、通知），
//    不重做 UI，只做"往现有界面说话"的通道。
// 2. 接管：mod 插件可以用 Lua 画自己的画面（canvas），画面生命期由 agent 管理，
//    卸载 mod 时恢复原生界面。
// 3. 按键：mod 可以申请接管 增大 / 减小 / 确定 三个逻辑按键，
//    未接管时按键继续走原生逻辑。

#pragma once

#include <functional>
#include <map>
#include <mutex>
#include <cstdint>
#include <string>

#include "sdkconfig.h"

#ifndef CONFIG_USE_EMOTE_MESSAGE_STYLE
#define AGENT_HAVE_LVGL 1
#endif

#ifdef AGENT_HAVE_LVGL
struct _lv_obj_t;
#endif

class AgentUI {
public:
    enum class ButtonEvent { kPressDown, kPressUp, kClick, kLongPress, kDoubleClick };
    using ButtonHandler = std::function<bool(ButtonEvent)>;

    static AgentUI& GetInstance();

    // ---- 回显 ----
    void Status(const std::string& text);
    void Notify(const std::string& text, int duration_ms = 3000);
    void Message(const std::string& role, const std::string& content);
    bool Emotion(const std::string& emotion);
    void ClearMessages();
    bool Available() const;
    void ScreenSize(int* width, int* height) const;

    // ---- 画面接管 ----
    bool BeginCanvas(int width = 0, int height = 0);  // 0 = 用屏幕尺寸
    void EndCanvas();
    bool CanvasActive() const { return canvas_ != nullptr; }
    void Clear(int color_hex);
    void Pixel(int x, int y, int color_hex);
    void Rect(int x, int y, int w, int h, int color_hex, bool filled = true);
    void Text(int x, int y, const std::string& text, int color_hex, int font_size = 0);
    void Flush();
    // 直接把 RGB565 裸图贴进 canvas（尺寸必须与 canvas 一致）
    bool BlitRgb565(const uint8_t* data, int w, int h);

    // ---- 按键接管 ----
    void BindButton(const std::string& role, ButtonHandler handler);
    void UnbindButton(const std::string& role);
    void UnbindAllButtons();
    // 返回 true 表示事件已被接管，调用方（Button）不应再走原生逻辑。
    bool DispatchButton(const char* role, ButtonEvent event);

    // ---- 布局挂载：Lua 给坐标，C 层翻成 LVGL ----
    // 语义是"在原生界面之上叠一层声明式布局"，不重画小智自己的 UI；
    // 布局由 /runtime/display/adapter.lua 按面板尺寸算出来，换屏不用重编译。
    struct MountRect {
        int x = 0;
        int y = 0;
        int w = 0;
        int h = 0;
    };

    struct LayoutSpec {
        std::string key;        // 布局标识，显示在状态条上
        int status_h = 0;       // 状态条高度，0 = 不画
        int text_lines = 0;     // 文字区占位行数
        MountRect emote;        // 表情/图形占位
        MountRect text;         // 文字区
        MountRect btn_inc;      // 增大
        MountRect btn_confirm;  // 确定
        MountRect btn_dec;      // 减小
        std::string label_inc = "上";
        std::string label_confirm = "确定";
        std::string label_dec = "下";
    };

    bool MountLayout(const LayoutSpec& layout);
    void UnmountLayout();
    bool LayoutActive() const;

private:
    AgentUI() = default;

    std::mutex mutex_;
    std::map<std::string, ButtonHandler> button_handlers_;
#ifdef AGENT_HAVE_LVGL
    _lv_obj_t* canvas_ = nullptr;
    _lv_obj_t* layout_root_ = nullptr;
    void* canvas_buf_ = nullptr;
    int canvas_w_ = 0;
    int canvas_h_ = 0;
#endif
};
