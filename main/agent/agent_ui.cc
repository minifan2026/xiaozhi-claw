#include "agent_ui.h"

#include <cstring>

#include <esp_heap_caps.h>
#include <esp_log.h>

#include "board.h"
#include "display.h"

#ifdef AGENT_HAVE_LVGL
#include <lvgl.h>
#include "display/lvgl_display/lvgl_font.h"
#endif

static const char* TAG = "AgentUI";

AgentUI& AgentUI::GetInstance() {
    static AgentUI instance;
    return instance;
}

static Display* GetDisplay() {
    Display* display = Board::GetInstance().GetDisplay();
    if (display == nullptr) {
        return nullptr;
    }
    return display;
}

bool AgentUI::Available() const {
    return GetDisplay() != nullptr;
}

void AgentUI::ScreenSize(int* width, int* height) const {
    Display* display = GetDisplay();
    int w = display != nullptr ? display->width() : 0;
    int h = display != nullptr ? display->height() : 0;
    if (width != nullptr) {
        *width = w;
    }
    if (height != nullptr) {
        *height = h;
    }
}

void AgentUI::Status(const std::string& text) {
    Display* display = GetDisplay();
    if (display == nullptr) {
        return;
    }
    DisplayLockGuard guard(display);
    if (!guard) {
        return;
    }
    display->SetStatus(text.c_str());
}

void AgentUI::Notify(const std::string& text, int duration_ms) {
    Display* display = GetDisplay();
    if (display == nullptr) {
        return;
    }
    DisplayLockGuard guard(display);
    if (!guard) {
        return;
    }
    display->ShowNotification(text, duration_ms);
}

void AgentUI::Message(const std::string& role, const std::string& content) {
    Display* display = GetDisplay();
    if (display == nullptr) {
        return;
    }
    DisplayLockGuard guard(display);
    if (!guard) {
        return;
    }
    display->SetChatMessage(role.c_str(), content.c_str());
}

bool AgentUI::Emotion(const std::string& emotion) {
    Display* display = GetDisplay();
    if (display == nullptr) {
        return false;
    }
    DisplayLockGuard guard(display);
    if (!guard) {
        return false;
    }
    return display->SetEmotion(emotion.c_str());
}

void AgentUI::ClearMessages() {
    Display* display = GetDisplay();
    if (display == nullptr) {
        return;
    }
    DisplayLockGuard guard(display);
    if (!guard) {
        return;
    }
    display->ClearChatMessages();
}

bool AgentUI::BeginCanvas(int width, int height) {
#ifdef AGENT_HAVE_LVGL
    Display* display = GetDisplay();
    if (display == nullptr) {
        return false;
    }
    DisplayLockGuard guard(display);
    if (!guard) {
        return false;
    }
    if (canvas_ != nullptr) {
        return true;
    }
    if (width <= 0 || height <= 0) {
        width = display->width();
        height = display->height();
    }
    if (width <= 0 || height <= 0) {
        return false;
    }

    size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 2;
    void* buf = nullptr;
#if CONFIG_SPIRAM
    buf = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (buf == nullptr) {
        buf = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
    }
    if (buf == nullptr) {
        ESP_LOGE(TAG, "no memory for canvas %dx%d", width, height);
        return false;
    }

    canvas_ = lv_canvas_create(lv_layer_top());
    if (canvas_ == nullptr) {
        heap_caps_free(buf);
        return false;
    }
    lv_canvas_set_buffer(canvas_, buf, width, height, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_pos(canvas_, 0, 0);
    lv_obj_remove_flag(canvas_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(canvas_, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_canvas_fill_bg(canvas_, lv_color_black(), LV_OPA_COVER);
    lv_obj_move_foreground(canvas_);
    canvas_buf_ = buf;
    canvas_w_ = width;
    canvas_h_ = height;
    ESP_LOGI(TAG, "canvas taken over: %dx%d", width, height);
    return true;
#else
    (void)width;
    (void)height;
    return false;
#endif
}

void AgentUI::EndCanvas() {
#ifdef AGENT_HAVE_LVGL
    Display* display = GetDisplay();
    if (display == nullptr) {
        return;
    }
    DisplayLockGuard guard(display);
    if (!guard) {
        return;
    }
    if (canvas_ != nullptr) {
        lv_obj_delete(canvas_);
        canvas_ = nullptr;
    }
    if (canvas_buf_ != nullptr) {
        heap_caps_free(canvas_buf_);
        canvas_buf_ = nullptr;
    }
    canvas_w_ = canvas_h_ = 0;
    ESP_LOGI(TAG, "canvas released, back to native UI");
#endif
}

void AgentUI::Clear(int color_hex) {
#ifdef AGENT_HAVE_LVGL
    Display* display = GetDisplay();
    if (display == nullptr || canvas_ == nullptr) {
        return;
    }
    DisplayLockGuard guard(display);
    if (!guard) {
        return;
    }
    lv_canvas_fill_bg(canvas_, lv_color_hex(static_cast<uint32_t>(color_hex)), LV_OPA_COVER);
#endif
}

void AgentUI::Pixel(int x, int y, int color_hex) {
#ifdef AGENT_HAVE_LVGL
    Display* display = GetDisplay();
    if (display == nullptr || canvas_ == nullptr) {
        return;
    }
    if (x < 0 || y < 0 || x >= canvas_w_ || y >= canvas_h_) {
        return;
    }
    DisplayLockGuard guard(display);
    if (!guard) {
        return;
    }
    lv_canvas_set_px(canvas_, x, y, lv_color_hex(static_cast<uint32_t>(color_hex)), LV_OPA_COVER);
#endif
}

void AgentUI::Rect(int x, int y, int w, int h, int color_hex, bool filled) {
#ifdef AGENT_HAVE_LVGL
    Display* display = GetDisplay();
    if (display == nullptr || canvas_ == nullptr || w <= 0 || h <= 0) {
        return;
    }
    DisplayLockGuard guard(display);
    if (!guard) {
        return;
    }
    lv_draw_rect_dsc_t dsc;
    lv_draw_rect_dsc_init(&dsc);
    dsc.radius = 0;
    if (filled) {
        dsc.bg_color = lv_color_hex(static_cast<uint32_t>(color_hex));
        dsc.bg_opa = LV_OPA_COVER;
    } else {
        dsc.border_color = lv_color_hex(static_cast<uint32_t>(color_hex));
        dsc.border_opa = LV_OPA_COVER;
        dsc.border_width = 1;
    }
    // LVGL 9.5 已移除 lv_canvas_draw_rect，改为在 canvas 的 layer 上直接绘制
    lv_layer_t layer;
    lv_canvas_init_layer(canvas_, &layer);
    lv_area_t area;
    area.x1 = x;
    area.y1 = y;
    area.x2 = x + w - 1;
    area.y2 = y + h - 1;
    // 裁剪到画布范围
    if (area.x2 > canvas_w_ - 1) area.x2 = canvas_w_ - 1;
    if (area.y2 > canvas_h_ - 1) area.y2 = canvas_h_ - 1;
    lv_draw_rect(&layer, &dsc, &area);
    lv_canvas_finish_layer(canvas_, &layer);
#endif
}

void AgentUI::Text(int x, int y, const std::string& text, int color_hex, int font_size) {
#ifdef AGENT_HAVE_LVGL
    Display* display = GetDisplay();
    if (display == nullptr || canvas_ == nullptr || text.empty()) {
        return;
    }
    if (x >= canvas_w_ || y >= canvas_h_ || x < 0 || y < 0) {
        return;
    }
    (void)font_size;  // 字体由屏驱动提供的文本字体决定，避免每块板再链一份字体表
    DisplayLockGuard guard(display);
    if (!guard) {
        return;
    }
    // 优先用当前主题的文本字体（zh-CN 下是带 CJK 的 common 字体），
    // 只有拿不到时才退回 LVGL 默认字体（纯拉丁，中文会缺字）。
    const lv_font_t* text_font = LV_FONT_DEFAULT;
    if (Theme* theme = display->GetTheme(); theme != nullptr) {
        if (auto font = theme->GetTextFont(); font != nullptr) {
            if (const lv_font_t* f = font->font(); f != nullptr) {
                text_font = f;
            }
        }
    }
    lv_draw_label_dsc_t dsc;
    lv_draw_label_dsc_init(&dsc);
    dsc.color = lv_color_hex(static_cast<uint32_t>(color_hex));
    dsc.font = text_font;
    lv_layer_t layer;
    lv_canvas_init_layer(canvas_, &layer);
    lv_area_t area;
    area.x1 = x;
    area.y1 = y;
    area.x2 = canvas_w_ - 1;
    area.y2 = canvas_h_ - 1;
    // text 在本次调用内保持有效，layer 绘制是同步的
    dsc.text = text.c_str();
    lv_draw_label(&layer, &dsc, &area);
    lv_canvas_finish_layer(canvas_, &layer);
#endif
}

void AgentUI::Flush() {
#ifdef AGENT_HAVE_LVGL
    Display* display = GetDisplay();
    if (display == nullptr || canvas_ == nullptr) {
        return;
    }
    DisplayLockGuard guard(display);
    if (!guard) {
        return;
    }
    lv_obj_invalidate(canvas_);
#endif
}

// 裸图贴进 canvas：一次 memcpy，不做解码（解码在 PC 侧做，MCU 只搬像素）
bool AgentUI::BlitRgb565(const uint8_t* data, int w, int h) {
#ifdef AGENT_HAVE_LVGL
    if (data == nullptr || canvas_ == nullptr || canvas_buf_ == nullptr) {
        return false;
    }
    if (w != canvas_w_ || h != canvas_h_) {
        return false;
    }
    Display* display = GetDisplay();
    if (display == nullptr) {
        return false;
    }
    DisplayLockGuard guard(display);
    if (!guard) {
        return false;
    }
    memcpy(canvas_buf_, data, static_cast<size_t>(w) * h * 2);
    lv_obj_invalidate(canvas_);
    return true;
#else
    (void)data;
    (void)w;
    (void)h;
    return false;
#endif
}
void AgentUI::BindButton(const std::string& role, ButtonHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    button_handlers_[role] = std::move(handler);
}

void AgentUI::UnbindButton(const std::string& role) {
    std::lock_guard<std::mutex> lock(mutex_);
    button_handlers_.erase(role);
}

void AgentUI::UnbindAllButtons() {
    std::lock_guard<std::mutex> lock(mutex_);
    button_handlers_.clear();
}

bool AgentUI::DispatchButton(const char* role, ButtonEvent event) {
    if (role == nullptr) {
        return false;
    }
    ButtonHandler handler;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = button_handlers_.find(role);
        if (it == button_handlers_.end()) {
            return false;
        }
        handler = it->second;
    }
    if (!handler) {
        return false;
    }
    return handler(event);
}

