// agent_startup.cc —— 开机 STARTUP：C 只写事实，决策交给 /sys/startup.lua
//
// 设计：
//   - C 侧不判断"该挂哪个屏、该做什么"，只把硬件事实写成 /data/sysinfo.txt；
//   - 然后执行系统级 /sys/startup.lua（agent 不可读不可写），由 Lua 内联决定开机流程；
//   - 于是换屏、换板子只要换 Lua 模块，固件不用重编：一个镜像，只要是 S3 就能跑。
#include "agent_startup.h"

#include <cstdio>
#include <cstring>

#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_psram.h"
#include "esp_app_desc.h"
#include "esp_log.h"

#include "agent_engine.h"
#include "agent_runtime.h"
#include "board.h"
#include "display.h"

static const char* TAG = "AgentStartup";

namespace agent {

static const char* ChipName(esp_chip_model_t model) {
    switch (model) {
        case CHIP_ESP32:   return "ESP32";
        case CHIP_ESP32S2: return "ESP32-S2";
        case CHIP_ESP32S3: return "ESP32-S3";
        case CHIP_ESP32C3: return "ESP32-C3";
        case CHIP_ESP32C2: return "ESP32-C2";
        case CHIP_ESP32C6: return "ESP32-C6";
        case CHIP_ESP32H2: return "ESP32-H2";
        case CHIP_ESP32P4: return "ESP32-P4";
        default:           return "ESP32-?";
    }
}

std::string BuildSysinfoText() {
    std::string s;
    char line[192];

    esp_chip_info_t chip{};
    esp_chip_info(&chip);
    snprintf(line, sizeof(line), "chip=%s\n", ChipName(chip.model));
    s += line;
    snprintf(line, sizeof(line), "chip_cores=%d\n", chip.cores);
    s += line;
    snprintf(line, sizeof(line), "chip_rev=%d.%d\n", chip.revision / 100, chip.revision % 100);
    s += line;

    uint32_t flash_size = 0;
    if (esp_flash_get_size(nullptr, &flash_size) == ESP_OK) {
        snprintf(line, sizeof(line), "flash_mb=%u\n", static_cast<unsigned>(flash_size / (1024 * 1024)));
        s += line;
    }
    size_t psram = esp_psram_get_size();
    snprintf(line, sizeof(line), "psram_kb=%u\n", static_cast<unsigned>(psram / 1024));
    s += line;

    int w = 0, h = 0;
    auto* display = Board::GetInstance().GetDisplay();
    if (display != nullptr) {
        w = display->width();
        h = display->height();
    }
    snprintf(line, sizeof(line), "panel_w=%d\npanel_h=%d\n", w, h);
    s += line;
    snprintf(line, sizeof(line), "panel_mono=%d\n",
             (display != nullptr && display->IsMonochrome()) ? 1 : 0);
    s += line;

    snprintf(line, sizeof(line), "free_kb=%u\n",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_DEFAULT) / 1024));
    s += line;
    snprintf(line, sizeof(line), "version=%s\n", esp_app_get_description()->version);
    s += line;
    snprintf(line, sizeof(line), "agent_version=%s\n", "0.2.1");
    s += line;
    return s;
}

void StartupOnce() {
    // 1) 事实落盘（/data 是 user 级，agent 能读；写不进去也不影响启动）
    const std::string info = BuildSysinfoText();
    if (Runtime::Get().Mounted(AGENT_DIR_DATA)) {
        FILE* f = fopen("/data/sysinfo.txt", "wb");
        if (f != nullptr) {
            fwrite(info.data(), 1, info.size(), f);
            fclose(f);
            ESP_LOGI(TAG, "sysinfo -> /data/sysinfo.txt");
        }
    }

    // 2) 系统 STARTUP（Lua 决定开机流程）：只跑一次，dofile 拿模块再调 run()
    FILE* probe = fopen("/sys/startup.lua", "rb");
    if (probe == nullptr) {
        ESP_LOGW(TAG, "/sys/startup.lua 不存在，跳过 STARTUP");
        return;
    }
    fclose(probe);

    auto run = LuaEngine::GetInstance().Exec(
        "__startup = dofile('/sys/startup.lua')\nreturn __startup.run()", "=startup_run", 25000);
    if (!run.ok) {
        ESP_LOGW(TAG, "startup failed: %s", run.error.c_str());
        return;
    }
    ESP_LOGI(TAG, "%s", run.output.c_str());
}

}  // namespace agent