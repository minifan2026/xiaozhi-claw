// agent_ui.h —— UI 回显中枢
//
// 两件事：
// 1. 回显：把 Lua/agent 的输出写到小智原生 UI 上（状态栏、聊天气泡、通知），
//    不重做 UI，只做"往现有界面说话"的通道。
// 2. 画面接管：mod 插件可以用 Lua 在自己的 canvas 上画（ui.begin/fill/rect/text/flush），
//    画面生命期由 agent 管理，卸载时回到原生界面。
//
// 这里**没有**"额外 UI"：不往屏幕上叠状态条、占位框、三个按钮那一层。
// 屏幕长什么样由小智原生 UI 决定；想接管整屏就自己画 canvas，不画就什么都不加。
// 物理按键可以按角色绑定给 Lua（不占屏，纯粹把按键事件接走），未绑定时仍走原生逻辑。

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

private:
    AgentUI() = default;

    std::mutex mutex_;
    std::map<std::string, ButtonHandler> button_handlers_;
#ifdef AGENT_HAVE_LVGL
    _lv_obj_t* canvas_ = nullptr;
    void* canvas_buf_ = nullptr;
    int canvas_w_ = 0;
    int canvas_h_ = 0;
#endif
};
