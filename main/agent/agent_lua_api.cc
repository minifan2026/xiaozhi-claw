// agent_lua_api.cc —— Lua <-> 设备能力的绑定层
//
// 只暴露"设备真的能做的事"，不做假接口：
//   sys   系统信息 / 重启 / 延时 / 日志
//   fs    工作区文件读写（沙箱在 /agent 下）
//   ui    原生 UI 回显 + mod 画布接管 + 按键接管
//   gpio  扫描 / 读写 / ADC
//   net   HTTP / TCP 连通性探测 / DNS（设备无网络时返回可捕获错误，不 panic）
//   mcp   列出并同步调用设备自身的 MCP 工具
//   json  cJSON 编解码
//
// 网络这一层就是"底层做兼容"的位置：socket 类库没法整体搬进 ESP-IDF，
// 于是把 Lua 侧习惯的调用（http/tcp/dns）在 C 层用 lwIP + esp_http_client 落地。

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <strings.h>
#include <unistd.h>

#include <cstdio>

#include <cJSON.h>
#include <esp_chip_info.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_crt_bundle.h>
#include <esp_netif.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_rom_sys.h>
#include <esp_timer.h>
#include <driver/gpio.h>
#include <esp_adc/adc_oneshot.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

#include "agent/agent_engine.h"
#include "agent/agent_fs.h"
#include "agent/agent_ui.h"
#include "application.h"
#include "mcp_server.h"
#include "sdkconfig.h"

namespace agent {
// agent_v2_bindings.cc：v2 系统调用组（sys.exec/rt.*/net.download 与 rt.fs）
int OpenV2(lua_State* L);
}  // namespace agent

static const char* TAG = "AgentApi";

namespace {

LuaEngine& Engine() {
    return LuaEngine::GetInstance();
}

lua_State* LS() {
    return Engine().state();
}

void PushError(lua_State* L, const std::string& message) {
    lua_pushnil(L);
    lua_pushlstring(L, message.data(), message.size());
}

// ---------------- cJSON <-> Lua ----------------

cJSON* ToCJson(lua_State* L, int index);

void PushCJson(lua_State* L, const cJSON* item) {
    if (item == nullptr) {
        lua_pushnil(L);
        return;
    }
    if (cJSON_IsNull(item)) {
        lua_pushnil(L);
    } else if (cJSON_IsBool(item)) {
        lua_pushboolean(L, cJSON_IsTrue(item));
    } else if (cJSON_IsNumber(item)) {
        lua_pushnumber(L, item->valuedouble);
    } else if (cJSON_IsString(item)) {
        lua_pushstring(L, item->valuestring != nullptr ? item->valuestring : "");
    } else if (cJSON_IsArray(item)) {
        lua_newtable(L);
        int i = 1;
        const cJSON* child = nullptr;
        cJSON_ArrayForEach(child, item) {
            PushCJson(L, child);
            lua_rawseti(L, -2, i++);
        }
    } else if (cJSON_IsObject(item)) {
        lua_newtable(L);
        const cJSON* child = nullptr;
        cJSON_ArrayForEach(child, item) {
            if (child->string == nullptr) {
                continue;
            }
            PushCJson(L, child);
            lua_setfield(L, -2, child->string);
        }
    } else {
        lua_pushnil(L);
    }
}

cJSON* ToCJson(lua_State* L, int index) {
    index = lua_absindex(L, index);
    switch (lua_type(L, index)) {
        case LUA_TNIL:
            return cJSON_CreateNull();
        case LUA_TBOOLEAN:
            return cJSON_CreateBool(lua_toboolean(L, index));
        case LUA_TNUMBER:
            return cJSON_CreateNumber(lua_tonumber(L, index));
        case LUA_TSTRING: {
            size_t len = 0;
            const char* s = lua_tolstring(L, index, &len);
            return cJSON_CreateString(s);
        }
        case LUA_TTABLE: {
            // 判断是数组还是对象：1..n 连续整数键视为数组
            lua_Integer len = 0;
            lua_pushnil(L);
            while (lua_next(L, index) != 0) {
                lua_pop(L, 1);
                len++;
            }
            bool is_array = len > 0;
            for (lua_Integer i = 1; i <= len; ++i) {
                lua_rawgeti(L, index, i);
                bool present = !lua_isnil(L, -1);
                lua_pop(L, 1);
                if (!present) {
                    is_array = false;
                    break;
                }
            }
            if (len == 0) {
                return cJSON_CreateObject();
            }
            if (is_array) {
                cJSON* arr = cJSON_CreateArray();
                for (lua_Integer i = 1; i <= len; ++i) {
                    lua_rawgeti(L, index, i);
                    cJSON_AddItemToArray(arr, ToCJson(L, -1));
                    lua_pop(L, 1);
                }
                return arr;
            }
            cJSON* obj = cJSON_CreateObject();
            lua_pushnil(L);
            while (lua_next(L, index) != 0) {
                if (lua_type(L, -2) == LUA_TSTRING) {
                    const char* key = lua_tostring(L, -2);
                    cJSON_AddItemToObject(obj, key, ToCJson(L, -1));
                }
                lua_pop(L, 1);
            }
            return obj;
        }
        default:
            return cJSON_CreateNull();
    }
}

std::string SerializeCJson(cJSON* item, bool formatted = false) {
    if (item == nullptr) {
        return {};
    }
    char* text = formatted ? cJSON_Print(item) : cJSON_PrintUnformatted(item);
    std::string out = text != nullptr ? text : "";
    if (text != nullptr) {
        cJSON_free(text);
    }
    cJSON_Delete(item);
    return out;
}

// ---------------- sys ----------------

int l_sys_log(lua_State* L) {
    const char* msg = luaL_checkstring(L, 1);
    const char* level = luaL_optstring(L, 2, "i");
    if (level[0] == 'e') {
        ESP_LOGE("AgentScript", "%s", msg);
    } else if (level[0] == 'w') {
        ESP_LOGW("AgentScript", "%s", msg);
    } else if (level[0] == 'd') {
        ESP_LOGD("AgentScript", "%s", msg);
    } else {
        ESP_LOGI("AgentScript", "%s", msg);
    }
    return 0;
}

int l_sys_reboot(lua_State* L) {
    ESP_LOGW(TAG, "agent requested reboot");
    lua_pushboolean(L, 1);
    esp_restart();
    return 1;
}

int l_sys_delay(lua_State* L) {
    int ms = static_cast<int>(luaL_checkinteger(L, 1));
    if (ms > 0 && ms <= 60000) {
        vTaskDelay(pdMS_TO_TICKS(ms));
    }
    return 0;
}

int l_sys_info(lua_State* L) {
    lua_newtable(L);
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    lua_pushinteger(L, chip.model);
    lua_setfield(L, -2, "chip_model");
    lua_pushinteger(L, chip.cores);
    lua_setfield(L, -2, "cores");
    lua_pushinteger(L, chip.revision);
    lua_setfield(L, -2, "revision");
    lua_pushinteger(L, static_cast<lua_Integer>(esp_get_free_heap_size()));
    lua_setfield(L, -2, "free_heap");
    lua_pushinteger(L, static_cast<lua_Integer>(esp_get_minimum_free_heap_size()));
    lua_setfield(L, -2, "min_free_heap");
#if CONFIG_SPIRAM
    lua_pushinteger(L, static_cast<lua_Integer>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
    lua_setfield(L, -2, "free_psram");
#endif
    lua_pushinteger(L, static_cast<lua_Integer>(Engine().memory_used()));
    lua_setfield(L, -2, "lua_heap");
    lua_pushinteger(L, static_cast<lua_Integer>(esp_timer_get_time() / 1000000));
    lua_setfield(L, -2, "uptime_s");
    lua_pushstring(L, "lua 5.4");
    lua_setfield(L, -2, "lua_version");
    return 1;
}

int l_sys_filesystem(lua_State* L) {    size_t used = 0, total = 0;
    AgentFs::GetInstance().Usage(&used, &total);
    lua_newtable(L);
    lua_pushinteger(L, static_cast<lua_Integer>(used));
    lua_setfield(L, -2, "used");
    lua_pushinteger(L, static_cast<lua_Integer>(total));
    lua_setfield(L, -2, "total");
    lua_pushboolean(L, AgentFs::GetInstance().IsPersistent());
    lua_setfield(L, -2, "persistent");
    return 1;
}

// 插件开机自启是开发者级能力：编译期开关决定，运行时不可改。
int l_sys_mod_autostart(lua_State* L) {
#ifdef CONFIG_AGENT_MOD_ALLOW_AUTOSTART
    lua_pushboolean(L, 1);
#else
    lua_pushboolean(L, 0);
#endif
    return 1;
}

// sys.cue([enable]) —— 提示音总开关（OGG_POPUP / OGG_SUCCESS 这类"滴"的一声）
// 无参时返回当前是否开启；带参设置并写 /data/cue.txt，开机由 startup 读回来。
// 对话语音不受影响，只关短音效。
int l_sys_cue(lua_State* L) {
    auto& audio = Application::GetInstance().GetAudioService();
    if (lua_gettop(L) == 0) {
        lua_pushboolean(L, !audio.cue_muted());
        return 1;
    }
    bool enable = lua_toboolean(L, 1) != 0;
    bool persist = (lua_gettop(L) >= 2) ? (lua_toboolean(L, 2) != 0) : true;
    audio.SetCueMuted(!enable);
    if (persist) {
        AgentFs::GetInstance().WriteFile("/data/cue.txt", enable ? "1" : "0");
    }
    lua_pushboolean(L, enable);
    return 1;
}

int l_ui_size(lua_State* L) {
    int w = 0, h = 0;
    AgentUI::GetInstance().ScreenSize(&w, &h);
    lua_newtable(L);
    lua_pushinteger(L, w);
    lua_setfield(L, -2, "width");
    lua_pushinteger(L, h);
    lua_setfield(L, -2, "height");
    return 1;
}

// ---------------- fs ----------------

int l_fs_read(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    std::string data;
    if (!AgentFs::GetInstance().ReadFile(path, &data)) {
        PushError(L, std::string("cannot read ") + path);
        return 2;
    }
    lua_pushlstring(L, data.data(), data.size());
    return 1;
}

int l_fs_write(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    size_t len = 0;
    const char* data = luaL_checklstring(L, 2, &len);
    bool ok = AgentFs::GetInstance().WriteFile(path, std::string(data, len));
    lua_pushboolean(L, ok);
    if (!ok) {
        lua_pushstring(L, "write failed");
        return 2;
    }
    return 1;
}

int l_fs_append(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    size_t len = 0;
    const char* data = luaL_checklstring(L, 2, &len);
    lua_pushboolean(L, AgentFs::GetInstance().AppendFile(path, std::string(data, len)));
    return 1;
}

int l_fs_list(lua_State* L) {
    const char* path = luaL_optstring(L, 1, "/");
    auto items = AgentFs::GetInstance().List(path);
    lua_newtable(L);
    int i = 1;
    for (const auto& name : items) {
        lua_pushstring(L, name.c_str());
        lua_rawseti(L, -2, i++);
    }
    return 1;
}

int l_fs_exists(lua_State* L) {
    lua_pushboolean(L, AgentFs::GetInstance().Exists(luaL_checkstring(L, 1)));
    return 1;
}

int l_fs_isdir(lua_State* L) {
    lua_pushboolean(L, AgentFs::GetInstance().IsDir(luaL_checkstring(L, 1)));
    return 1;
}

int l_fs_remove(lua_State* L) {
    lua_pushboolean(L, AgentFs::GetInstance().Remove(luaL_checkstring(L, 1)));
    return 1;
}

int l_fs_mkdir(lua_State* L) {
    lua_pushboolean(L, AgentFs::GetInstance().Mkdirs(luaL_checkstring(L, 1)));
    return 1;
}

int l_fs_size(lua_State* L) {
    lua_pushinteger(L, static_cast<lua_Integer>(AgentFs::GetInstance().Size(luaL_checkstring(L, 1))));
    return 1;
}

// ---------------- ui ----------------

int l_ui_status(lua_State* L) {
    AgentUI::GetInstance().Status(luaL_checkstring(L, 1));
    return 0;
}

int l_ui_notify(lua_State* L) {
    const char* text = luaL_checkstring(L, 1);
    int duration = static_cast<int>(luaL_optinteger(L, 2, 3000));
    AgentUI::GetInstance().Notify(text, duration);
    return 0;
}

int l_ui_message(lua_State* L) {
    const char* role = luaL_optstring(L, 1, "assistant");
    const char* text = luaL_checkstring(L, 2);
    AgentUI::GetInstance().Message(role, text);
    return 0;
}

int l_ui_emotion(lua_State* L) {
    lua_pushboolean(L, AgentUI::GetInstance().Emotion(luaL_checkstring(L, 1)));
    return 1;
}

int l_ui_clear(lua_State* L) {
    AgentUI::GetInstance().ClearMessages();
    return 0;
}

int l_ui_begin(lua_State* L) {
    int w = static_cast<int>(luaL_optinteger(L, 1, 0));
    int h = static_cast<int>(luaL_optinteger(L, 2, 0));
    lua_pushboolean(L, AgentUI::GetInstance().BeginCanvas(w, h));
    return 1;
}

int l_ui_finish(lua_State* L) {
    AgentUI::GetInstance().EndCanvas();
    return 0;
}

int l_ui_fill(lua_State* L) {
    AgentUI::GetInstance().Clear(static_cast<int>(luaL_checkinteger(L, 1)));
    return 0;
}

int l_ui_pixel(lua_State* L) {
    AgentUI::GetInstance().Pixel(static_cast<int>(luaL_checkinteger(L, 1)),
                                 static_cast<int>(luaL_checkinteger(L, 2)),
                                 static_cast<int>(luaL_checkinteger(L, 3)));
    return 0;
}

int l_ui_rect(lua_State* L) {
    bool filled = lua_isnoneornil(L, 6) ? true : lua_toboolean(L, 6);
    AgentUI::GetInstance().Rect(static_cast<int>(luaL_checkinteger(L, 1)),
                                static_cast<int>(luaL_checkinteger(L, 2)),
                                static_cast<int>(luaL_checkinteger(L, 3)),
                                static_cast<int>(luaL_checkinteger(L, 4)),
                                static_cast<int>(luaL_checkinteger(L, 5)), filled);
    return 0;
}

int l_ui_text(lua_State* L) {
    AgentUI::GetInstance().Text(static_cast<int>(luaL_checkinteger(L, 1)),
                                static_cast<int>(luaL_checkinteger(L, 2)),
                                luaL_checkstring(L, 3),
                                static_cast<int>(luaL_optinteger(L, 4, 0xFFFFFF)),
                                static_cast<int>(luaL_optinteger(L, 5, 0)));
    return 0;
}

int l_ui_flush(lua_State* L) {
    AgentUI::GetInstance().Flush();
    return 0;
}

int l_ui_bind_button(lua_State* L) {
    const char* role = luaL_checkstring(L, 1);
    if (!lua_isfunction(L, 2)) {
        PushError(L, "handler must be a function");
        return 2;
    }
    // 在 registry 里保存回调，C 侧按键派发时再取出来调用。
    lua_pushvalue(L, 2);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    AgentUI::GetInstance().BindButton(role, [L, ref](AgentUI::ButtonEvent event) -> bool {
        lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
        const char* name = "click";
        switch (event) {
            case AgentUI::ButtonEvent::kPressDown:
                name = "down";
                break;
            case AgentUI::ButtonEvent::kPressUp:
                name = "up";
                break;
            case AgentUI::ButtonEvent::kClick:
                name = "click";
                break;
            case AgentUI::ButtonEvent::kLongPress:
                name = "long";
                break;
            case AgentUI::ButtonEvent::kDoubleClick:
                name = "double";
                break;
        }
        lua_pushstring(L, name);
        if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
            const char* err = lua_tostring(L, -1);
            ESP_LOGE(TAG, "button handler error: %s", err != nullptr ? err : "?");
            lua_pop(L, 1);
            return true;
        }
        bool consumed = lua_isnil(L, -1) ? false : lua_toboolean(L, -1);
        lua_pop(L, 1);
        return consumed;
    });
    lua_pushboolean(L, 1);
    return 1;
}

int l_ui_unbind_button(lua_State* L) {
    AgentUI::GetInstance().UnbindButton(luaL_checkstring(L, 1));
    return 0;
}

// ---------------- gpio ----------------

// S3 上真正能用的引脚：GPIO_IS_VALID_GPIO 已经排掉 22~25（不存在）
// 以及 26~32（SPI flash / PSRAM 专用）。所有入口都必须先过这一关，
// 否则写一个不存在的脚会"返回成功但什么也没发生"，最难查。
static bool PinUsable(int pin) {
    if (pin < 0 || pin >= GPIO_NUM_MAX) return false;
    if (!GPIO_IS_VALID_GPIO(static_cast<gpio_num_t>(pin))) return false;   // 22-25 不存在
#if CONFIG_IDF_TARGET_ESP32S3
    // 26-32 是 SPI0/1（外挂 flash）；33-37 在八线 PSRAM 模组（N16R8）上被 PSRAM 占用。
    // 这两段写下去不是没效果，就是把 flash 访问打挂，所以统一按不可用处理。
    if (pin >= 26 && pin <= 37) return false;
#endif
    return true;
}

static int PushPinError(lua_State* L, int pin) {
    lua_pushnil(L);
    lua_pushfstring(L, "invalid pin %d（本板可用 0-21、38-48；22-25 不存在，26-32 给 flash，33-37 给八线 PSRAM）", pin);
    return 2;
}

int l_gpio_mode(lua_State* L) {
    int pin = static_cast<int>(luaL_checkinteger(L, 1));
    const char* mode = luaL_optstring(L, 2, "in");
    if (!PinUsable(pin)) return PushPinError(L, pin);
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << pin;
    cfg.intr_type = GPIO_INTR_DISABLE;
    if (strcmp(mode, "out") == 0) {
        cfg.mode = GPIO_MODE_OUTPUT;
    } else if (strcmp(mode, "out_od") == 0) {
        cfg.mode = GPIO_MODE_INPUT_OUTPUT_OD;   // 开漏输出（I2C/共享总线）
        cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    } else if (strcmp(mode, "in_pullup") == 0) {
        cfg.mode = GPIO_MODE_INPUT;
        cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    } else if (strcmp(mode, "in_pulldown") == 0) {
        cfg.mode = GPIO_MODE_INPUT;
        cfg.pull_down_en = GPIO_PULLDOWN_ENABLE;
    } else if (strcmp(mode, "in") == 0) {
        cfg.mode = GPIO_MODE_INPUT;
    } else {
        lua_pushnil(L);
        lua_pushfstring(L, "unknown mode '%s'（out / out_od / in / in_pullup / in_pulldown）", mode);
        return 2;
    }
    esp_err_t err = gpio_config(&cfg);
    lua_pushboolean(L, err == ESP_OK);
    if (err != ESP_OK) {
        lua_pushstring(L, esp_err_to_name(err));
        return 2;
    }
    return 1;
}

// 把脚配成"输入+输出"。只设纯输出会关掉引脚的输入采样，之后 gpio_get_level()
// 恒返回 0 —— 表现就是"写成功了但读回来是低"，很多"GPIO 不好使"都是这个。
static void ConfigureOutput(int pin, bool open_drain) {
    gpio_config_t cfg = {};
    cfg.pin_bit_mask = 1ULL << pin;
    cfg.intr_type = GPIO_INTR_DISABLE;
    cfg.mode = open_drain ? GPIO_MODE_INPUT_OUTPUT_OD : GPIO_MODE_INPUT_OUTPUT;
    cfg.pull_up_en = open_drain ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    gpio_config(&cfg);
}

int l_gpio_write(lua_State* L) {
    int pin = static_cast<int>(luaL_checkinteger(L, 1));
    int level = static_cast<int>(luaL_checkinteger(L, 2));
    if (!PinUsable(pin)) return PushPinError(L, pin);
    auto gpio = static_cast<gpio_num_t>(pin);
    ConfigureOutput(pin, false);
    esp_err_t err = gpio_set_level(gpio, level ? 1 : 0);
    if (err != ESP_OK) {
        lua_pushnil(L);
        lua_pushstring(L, esp_err_to_name(err));
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

int l_gpio_read(lua_State* L) {
    int pin = static_cast<int>(luaL_checkinteger(L, 1));
    if (!PinUsable(pin)) return PushPinError(L, pin);
    lua_pushinteger(L, gpio_get_level(static_cast<gpio_num_t>(pin)));
    return 1;
}

// 扫描：把可用引脚过一遍，返回 pin -> level 的表。
// 只做"能读就读"，不去改任何引脚的方向（避免打断正在用的外设）。
int l_gpio_scan(lua_State* L) {
    lua_newtable(L);
    lua_newtable(L);  // levels
    for (int pin = 0; pin < GPIO_NUM_MAX; ++pin) {
        if (!GPIO_IS_VALID_GPIO(static_cast<gpio_num_t>(pin))) {
            continue;
        }
        lua_pushinteger(L, gpio_get_level(static_cast<gpio_num_t>(pin)));
        lua_setfield(L, -2, std::to_string(pin).c_str());
    }
    lua_setfield(L, -2, "levels");

    lua_newtable(L);  // pins 元信息
    lua_pushstring(L, "0-21,38-48");
    lua_setfield(L, -2, "usable");
    lua_pushstring(L, "22-25 不存在；26-32 flash 占用；33-37 八线 PSRAM 占用；19/20 是 USB-JTAG；43/44 是串口 TX/RX");
    lua_setfield(L, -2, "reserved");
    lua_setfield(L, -2, "pins");
    return 1;
}

// ---------------- net ----------------

// 联网前置判断：没有拿到 IP 就直接失败返回。
// 没有这一层，esp_http_client / getaddrinfo 会在 agent 任务里阻塞好几秒，
// 而 agent 任务受任务看门狗监控 —— 表现就是"用一下网络整台机器重启"。
static bool NetReady() {
    esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (netif == nullptr) return false;
    esp_netif_ip_info_t info = {};
    if (esp_netif_get_ip_info(netif, &info) != ESP_OK) return false;
    return info.ip.addr != 0;
}

int l_net_dns(lua_State* L) {
    if (!NetReady()) {
        lua_pushnil(L);
        lua_pushstring(L, "network down：设备还没连上 WiFi（先去配网）");
        return 2;
    }
    const char* host = luaL_checkstring(L, 1);
    struct addrinfo hints = {};
    hints.ai_family = AF_INET;
    struct addrinfo* res = nullptr;
    int err = getaddrinfo(host, nullptr, &hints, &res);
    if (err != 0 || res == nullptr) {
        PushError(L, std::string("dns failed: ") + host);
        return 2;
    }
    char ip[INET_ADDRSTRLEN] = {0};
    auto* addr = reinterpret_cast<struct sockaddr_in*>(res->ai_addr);
    inet_ntop(AF_INET, &addr->sin_addr, ip, sizeof(ip));
    freeaddrinfo(res);
    lua_pushstring(L, ip);
    return 1;
}


int l_gpio_toggle(lua_State* L) {
    int pin = static_cast<int>(luaL_checkinteger(L, 1));
    if (!PinUsable(pin)) return PushPinError(L, pin);
    auto gpio = static_cast<gpio_num_t>(pin);
    ConfigureOutput(pin, false);
    int level = gpio_get_level(gpio) ? 0 : 1;
    gpio_set_level(gpio, level);
    lua_pushinteger(L, level);
    return 1;
}

// gpio.pulse(pin, us) —— 拉高 us 微秒再拉低，适合点灯/触发外部芯片
int l_gpio_pulse(lua_State* L) {
    int pin = static_cast<int>(luaL_checkinteger(L, 1));
    int us = static_cast<int>(luaL_optinteger(L, 2, 10));
    if (!PinUsable(pin) || us <= 0) {
        lua_pushnil(L);
        lua_pushstring(L, "pulse: 参数不合法（引脚或微秒数）");
        return 2;
    }
    auto gpio = static_cast<gpio_num_t>(pin);
    ConfigureOutput(pin, false);
    gpio_set_level(gpio, 1);
    esp_rom_delay_us(static_cast<uint32_t>(us));
    gpio_set_level(gpio, 0);
    return 0;
}

// gpio.adc(ch) —— 一次性采样，返回原始值（0..4095）
// ch 0-9 → ADC1，ch 10-19 → ADC2。句柄缓存复用，避免每次采样都 init/del 一遍。
static adc_oneshot_unit_handle_t g_adc_handle[2] = {nullptr, nullptr};

static adc_oneshot_unit_handle_t GetAdcUnit(int idx) {
    if (idx < 0 || idx > 1) return nullptr;
    if (g_adc_handle[idx] != nullptr) return g_adc_handle[idx];
    adc_oneshot_unit_init_cfg_t init_cfg = {};
    init_cfg.unit_id = (idx == 0) ? ADC_UNIT_1 : ADC_UNIT_2;
    adc_oneshot_unit_handle_t handle = nullptr;
    if (adc_oneshot_new_unit(&init_cfg, &handle) != ESP_OK) return nullptr;
    g_adc_handle[idx] = handle;
    return handle;
}

int l_gpio_adc(lua_State* L) {
    int channel = static_cast<int>(luaL_checkinteger(L, 1));
    if (channel < 0 || channel > 19) {
        lua_pushnil(L);
        lua_pushstring(L, "invalid adc channel（0-9 = ADC1，10-19 = ADC2）");
        return 2;
    }
    int unit_idx = channel / 10;
    int chan = channel % 10;
    adc_oneshot_unit_handle_t handle = GetAdcUnit(unit_idx);
    if (handle == nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "adc unit init failed");
        return 2;
    }
    adc_oneshot_chan_cfg_t chan_cfg = {};
    chan_cfg.atten = ADC_ATTEN_DB_12;
    chan_cfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    esp_err_t err = adc_oneshot_config_channel(handle, static_cast<adc_channel_t>(chan), &chan_cfg);
    int raw = -1;
    if (err == ESP_OK) {
        err = adc_oneshot_read(handle, static_cast<adc_channel_t>(chan), &raw);
    }
    if (err != ESP_OK) {
        lua_pushnil(L);
        lua_pushfstring(L, "adc read failed: %s（ADC2 在 WiFi 打开时不可用）", esp_err_to_name(err));
        return 2;
    }
    lua_pushinteger(L, raw);
    return 1;
}
// TCP 连通性探测：等价于 shell 里的 ping，但走的是设备真的能用的 lwIP socket。
int l_net_probe(lua_State* L) {
    if (!NetReady()) {
        lua_pushnil(L);
        lua_pushstring(L, "network down：设备还没连上 WiFi");
        return 2;
    }
    const char* host = luaL_checkstring(L, 1);
    int port = static_cast<int>(luaL_optinteger(L, 2, 80));
    int timeout_ms = static_cast<int>(luaL_optinteger(L, 3, 3000));

    struct addrinfo hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    if (getaddrinfo(host, nullptr, &hints, &res) != 0 || res == nullptr) {
        PushError(L, "dns failed");
        return 2;
    }
    struct sockaddr_in addr = *reinterpret_cast<struct sockaddr_in*>(res->ai_addr);
    freeaddrinfo(res);
    addr.sin_port = htons(static_cast<uint16_t>(port));

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        PushError(L, "socket failed");
        return 2;
    }
    // 非阻塞 connect + select：之前用阻塞 connect，遇到不通的地址会卡住整个 agent 线程，
    // 表现就是"ping 一下超时、然后整台机器没反应"。
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    lua_newtable(L);
    int64_t start = esp_timer_get_time();
    int rc = connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr));
    if (rc < 0 && errno == EINPROGRESS) {
        fd_set wf;
        FD_ZERO(&wf);
        FD_SET(fd, &wf);
        struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
        int sel = select(fd + 1, nullptr, &wf, nullptr, &tv);
        if (sel > 0) {
            int so_err = 0;
            socklen_t len = sizeof(so_err);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &len) == 0 && so_err == 0) {
                rc = 0;
            } else {
                rc = -1;
            }
        } else {
            rc = -1;   // 超时或 select 出错
        }
    }
    int64_t cost_ms = (esp_timer_get_time() - start) / 1000;
    close(fd);

    lua_pushboolean(L, rc == 0);
    lua_setfield(L, -2, "ok");
    lua_pushinteger(L, static_cast<lua_Integer>(cost_ms));
    lua_setfield(L, -2, "ms");
    lua_pushinteger(L, port);
    lua_setfield(L, -2, "port");
    return 1;
}

// HTTP：GET/POST，返回 {status=, body=}
struct HttpCollector {
    std::string body;
    bool truncated = false;
};

esp_err_t HttpEventHandler(esp_http_client_event_t* evt) {
    auto* collector = static_cast<HttpCollector*>(evt->user_data);
    if (evt->event_id == HTTP_EVENT_ON_DATA && collector != nullptr && evt->data != nullptr) {
        constexpr size_t kMaxBody = 64 * 1024;
        if (collector->body.size() < kMaxBody) {
            size_t room = kMaxBody - collector->body.size();
            size_t n = static_cast<size_t>(evt->data_len);
            if (n > room) {
                n = room;
                collector->truncated = true;
            }
            collector->body.append(static_cast<const char*>(evt->data), n);
        } else {
            collector->truncated = true;
        }
    } else if (evt->event_id == HTTP_EVENT_ON_CONNECTED) {
        ESP_LOGD("agent_net", "http connected");
    } else if (evt->event_id == HTTP_EVENT_ERROR) {
        ESP_LOGW("agent_net", "http transport error");
    }
    return ESP_OK;
}

// https 默认走 IDF 自带的根证书包（CONFIG_MBEDTLS_CERTIFICATE_BUNDLE=y）。
// net.insecure(true) 可以临时关掉校验，用于自签名的内网服务 —— 默认永远是校验的。
static bool g_http_insecure = false;

int l_net_insecure(lua_State* L) {
    if (lua_isnoneornil(L, 1)) {
        lua_pushboolean(L, g_http_insecure);
        return 1;
    }
    g_http_insecure = lua_toboolean(L, 1) != 0;
    lua_pushboolean(L, g_http_insecure);
    return 1;
}

// net.http 三种写法都收：
//   net.http(url[, method[, body[, headers[, timeout]]]])
//   net.http(method, url[, body[, headers[, timeout]]])    ← Lua 侧习惯写法
//   net.http{ url=, method=, body=, headers={}, timeout=, insecure= }
// https 默认挂 IDF 根证书包做校验；insecure=true 或 net.insecure(true) 才关校验（自签名内网用）。
int l_net_http(lua_State* L) {
    auto is_method = [](const char* s) {
        return s != nullptr && (strcasecmp(s, "GET") == 0 || strcasecmp(s, "POST") == 0 ||
                                strcasecmp(s, "PUT") == 0 || strcasecmp(s, "DELETE") == 0 ||
                                strcasecmp(s, "HEAD") == 0);
    };

    const char* url = nullptr;
    const char* method = "GET";
    const char* body = "";
    int headers_index = 0;
    int timeout_ms = 8000;
    bool table_insecure = false;

    if (lua_istable(L, 1)) {
        lua_getfield(L, 1, "url");
        if (lua_isstring(L, -1)) url = lua_tostring(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "method");
        if (lua_isstring(L, -1)) method = lua_tostring(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "body");
        if (lua_isstring(L, -1)) body = lua_tostring(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "insecure");
        table_insecure = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 1, "timeout");
        if (lua_isnumber(L, -1)) timeout_ms = static_cast<int>(lua_tointeger(L, -1));
        lua_pop(L, 1);
        lua_getfield(L, 1, "headers");
        if (lua_istable(L, -1)) {
            headers_index = lua_gettop(L);   // 留在栈上给后面取头
        } else {
            lua_pop(L, 1);
        }
        if (url == nullptr) {
            lua_pushnil(L);
            lua_pushstring(L, "http: 表写法缺少 url");
            return 2;
        }
    } else {
        const char* a1 = luaL_checkstring(L, 1);
        const char* a2 = luaL_optstring(L, 2, "");
        if (is_method(a1) && a2[0] != '\0') {
            method = a1;
            url = a2;
        } else {
            url = a1;
            if (is_method(a2)) method = a2;
        }
        body = luaL_optstring(L, 3, "");
        if (lua_istable(L, 4)) headers_index = 4;
        if (lua_isnumber(L, 5)) timeout_ms = static_cast<int>(lua_tointeger(L, 5));
        else if (!is_method(a2) && lua_isnumber(L, 4)) timeout_ms = static_cast<int>(lua_tointeger(L, 4));
    }
    if (timeout_ms < 1000) {
        timeout_ms = 1000;
    } else if (timeout_ms > 20000) {
        timeout_ms = 20000;   // 上限压低：agent 任务被任务看门狗盯着，不能无限等
    }
    if (!NetReady()) {
        lua_pushnil(L);
        lua_pushstring(L, "network down：设备还没连上 WiFi（先去配网）");
        return 2;
    }

    HttpCollector collector;
    esp_http_client_config_t config = {};
    config.url = url;
    config.timeout_ms = timeout_ms;
    config.disable_auto_redirect = false;
    config.event_handler = HttpEventHandler;
    config.user_data = &collector;
    // https：默认挂 IDF 根证书包，否则校验必然失败（这是之前 https 一直不通的根因）
    bool insecure = g_http_insecure || table_insecure;
    if (!insecure && url != nullptr && strncasecmp(url, "https://", 8) == 0) {
        config.crt_bundle_attach = esp_crt_bundle_attach;
    }
    config.skip_cert_common_name_check = insecure;

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == nullptr) {
        PushError(L, "http init failed");
        return 2;
    }

    // 头表：{"Key" = "Value"}；值可以是字符串或数字
    if (headers_index > 0) {
        lua_pushnil(L);
        while (lua_next(L, headers_index) != 0) {
            if (lua_isstring(L, -2) && lua_isstring(L, -1)) {
                esp_http_client_set_header(client, lua_tostring(L, -2), lua_tostring(L, -1));
            }
            lua_pop(L, 1);
        }
    }

    if (strcasecmp(method, "POST") == 0) {
        esp_http_client_set_method(client, HTTP_METHOD_POST);
        bool has_ct = false;
        if (headers_index > 0) {
            lua_pushnil(L);
            while (lua_next(L, headers_index) != 0) {
                if (lua_isstring(L, -2) && strcasecmp(lua_tostring(L, -2), "Content-Type") == 0) {
                    has_ct = true;
                }
                lua_pop(L, 1);
            }
        }
        if (!has_ct) {
            esp_http_client_set_header(client, "Content-Type", "application/json");
        }
        esp_http_client_set_post_field(client, body, static_cast<int>(strlen(body)));
    } else if (strcasecmp(method, "PUT") == 0) {
        esp_http_client_set_method(client, HTTP_METHOD_PUT);
        esp_http_client_set_post_field(client, body, static_cast<int>(strlen(body)));
    } else if (strcasecmp(method, "HEAD") == 0) {
        esp_http_client_set_method(client, HTTP_METHOD_HEAD);
    } else if (strcasecmp(method, "DELETE") == 0) {
        esp_http_client_set_method(client, HTTP_METHOD_DELETE);
    } else {
        esp_http_client_set_method(client, HTTP_METHOD_GET);
    }

    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK) {
        std::string msg = std::string("http failed: ") + esp_err_to_name(err);
        if (status > 0) msg += " (status " + std::to_string(status) + ")";
        if (config.crt_bundle_attach == nullptr && strncasecmp(url, "https://", 8) == 0) {
            msg += " [insecure 模式，未校验证书]";
        }
        PushError(L, msg);
        return 2;
    }

    lua_newtable(L);
    lua_pushinteger(L, status);
    lua_setfield(L, -2, "status");
    lua_pushlstring(L, collector.body.data(), collector.body.size());
    lua_setfield(L, -2, "body");
    lua_pushboolean(L, collector.truncated);
    lua_setfield(L, -2, "truncated");
    lua_pushstring(L, url);
    lua_setfield(L, -2, "url");
    if (strncasecmp(url, "https://", 8) == 0) {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, "tls");
    }
    return 1;
}

// ---------------- 设备互联（节点） ----------------
// 协议见 agent_node.h：一行文本、UDP。
// net.node_call(ip, "w 4 1" | 完整帧 "XZ1 key w 4 1", [port], [timeout_ms]) -> 应答字符串
// net.discover([timeout_ms]) -> { {name=,ip=,port=}, ... }
int l_net_node_call(lua_State* L) {
    if (!NetReady()) {
        lua_pushnil(L);
        lua_pushstring(L, "network down：本机还没连上 WiFi");
        return 2;
    }
    const char* ip = luaL_checkstring(L, 1);
    const char* body = luaL_checkstring(L, 2);
    int port = static_cast<int>(luaL_optinteger(L, 3, 8899));
    int timeout_ms = static_cast<int>(luaL_optinteger(L, 4, 1500));

    std::string frame;
    if (strncmp(body, "XZ1 ", 4) == 0) {
        frame = body;
    } else {
        frame = std::string("XZ1  ") + body;   // 空 token，由 Lua 侧拼好密钥
    }

    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        lua_pushnil(L);
        lua_pushfstring(L, "bad ip: %s", ip);
        return 2;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        lua_pushnil(L);
        lua_pushstring(L, "socket failed");
        return 2;
    }
    struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    if (sendto(fd, frame.c_str(), frame.size(), 0,
               reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        close(fd);
        lua_pushnil(L);
        lua_pushstring(L, "send failed");
        return 2;
    }
    char buf[512];
    struct sockaddr_in from = {};
    socklen_t from_len = sizeof(from);
    int n = recvfrom(fd, buf, sizeof(buf) - 1, 0, reinterpret_cast<struct sockaddr*>(&from), &from_len);
    close(fd);
    if (n <= 0) {
        lua_pushnil(L);
        lua_pushstring(L, "timeout");
        return 2;
    }
    buf[n] = '\0';
    lua_pushlstring(L, buf, static_cast<size_t>(n));
    return 1;
}

int l_net_discover(lua_State* L) {
    int timeout_ms = static_cast<int>(luaL_optinteger(L, 1, 2500));
    int port = static_cast<int>(luaL_optinteger(L, 2, 8899));

    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    lua_newtable(L);
    if (!NetReady()) {
        lua_pushstring(L, "network down");
        lua_setfield(L, -2, "error");
        close(fd);
        return 1;
    }
    if (fd < 0) return 1;
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &opt, sizeof(opt));
    struct timeval tv = {0, 200 * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    struct sockaddr_in bc = {};
    bc.sin_family = AF_INET;
    bc.sin_port = htons(static_cast<uint16_t>(port));
    bc.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    const char probe[] = "XZD";
    // 广播发三次，抵消丢包
    for (int i = 0; i < 3; ++i) {
        sendto(fd, probe, 3, 0, reinterpret_cast<struct sockaddr*>(&bc), sizeof(bc));
        vTaskDelay(pdMS_TO_TICKS(30));
    }

    int64_t deadline = esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000;
    int idx = 1;
    char buf[512];
    while (esp_timer_get_time() < deadline) {
        struct sockaddr_in from = {};
        socklen_t from_len = sizeof(from);
        int n = recvfrom(fd, buf, sizeof(buf) - 1, 0, reinterpret_cast<struct sockaddr*>(&from), &from_len);
        if (n <= 0) continue;
        buf[n] = '\0';
        // XZN <name> <port> <chip>
        char name[64] = {0};
        int nport = 0;
        char chip[24] = {0};
        if (sscanf(buf, "XZN %63s %d %23s", name, &nport, chip) >= 2) {
            char ip[32] = {0};
            inet_ntoa_r(from.sin_addr, ip, sizeof(ip));
            lua_newtable(L);
            lua_pushstring(L, name);
            lua_setfield(L, -2, "name");
            lua_pushstring(L, ip);
            lua_setfield(L, -2, "ip");
            lua_pushinteger(L, nport);
            lua_setfield(L, -2, "port");
            lua_pushstring(L, chip);
            lua_setfield(L, -2, "chip");
            lua_rawseti(L, -2, idx++);
        }
    }
    close(fd);
    return 1;
}

// ---------------- mcp ----------------

int l_mcp_list(lua_State* L) {
    std::string json = McpServer::GetInstance().ToolsJson();
    cJSON* arr = cJSON_Parse(json.c_str());
    PushCJson(L, arr);
    cJSON_Delete(arr);
    return 1;
}

int l_mcp_call(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    cJSON* args = nullptr;
    if (lua_istable(L, 2)) {
        args = ToCJson(L, 2);
    }
    auto result = McpServer::GetInstance().CallTool(name, args);
    if (args != nullptr) {
        cJSON_Delete(args);
    }
    if (!result) {
        PushError(L, result.error());
        return 2;
    }
    lua_pushlstring(L, result->data(), result->size());
    return 1;
}

// 把 Lua 侧声明的参数规格翻译成 MCP 的 PropertyList。
// spec: { name = "string|integer|number|boolean", default = 任意值 }
static bool BuildPropertyList(lua_State* L, int index, PropertyList* out) {
    if (!lua_istable(L, index)) {
        return true;  // 没有参数
    }
    int n = static_cast<int>(lua_rawlen(L, index));
    for (int i = 1; i <= n; ++i) {
        if (lua_rawgeti(L, index, i) != LUA_TTABLE) {
            lua_pop(L, 1);
            continue;
        }
        if (lua_getfield(L, -1, "name") != LUA_TSTRING) {
            lua_pop(L, 2);
            continue;
        }
        std::string name = lua_tostring(L, -1);
        lua_pop(L, 1);

        PropertyType type = kPropertyTypeString;
        if (lua_getfield(L, -1, "type") == LUA_TSTRING) {
            std::string t = lua_tostring(L, -1);
            if (t == "integer") {
                type = kPropertyTypeInteger;
            } else if (t == "number") {
                type = kPropertyTypeNumber;
            } else if (t == "boolean") {
                type = kPropertyTypeBoolean;
            }
        }
        lua_pop(L, 1);

        int default_type = lua_getfield(L, -1, "default");
        if (default_type == LUA_TBOOLEAN) {
            out->AddProperty(Property(name, type, static_cast<bool>(lua_toboolean(L, -1))));
        } else if (default_type == LUA_TNUMBER) {
            if (type == kPropertyTypeInteger) {
                out->AddProperty(
                    Property(name, type, static_cast<int>(lua_tointeger(L, -1))));
            } else {
                out->AddProperty(Property(name, type, static_cast<double>(lua_tonumber(L, -1))));
            }
        } else if (default_type == LUA_TSTRING) {
            out->AddProperty(Property(name, type, std::string(lua_tostring(L, -1))));
        } else {
            out->AddProperty(Property(name, type));
        }
        lua_pop(L, 2);  // default + 参数表本身
    }
    return true;
}

// 把 PropertyList 还原成 JSON 对象，交给 Lua 的 handler(args)
static cJSON* PropertyListToJson(const PropertyList& source) {
    cJSON* root = cJSON_CreateObject();
    if (root == nullptr) {
        return nullptr;
    }
    // PropertyList 的 begin/end 只有非 const 版本，这里考一份再遍历
    PropertyList properties = source;
    for (const auto& property : properties) {
        switch (property.type()) {
            case kPropertyTypeBoolean:
                cJSON_AddBoolToObject(root, property.name().c_str(),
                                      property.value<bool>() ? 1 : 0);
                break;
            case kPropertyTypeInteger:
                cJSON_AddNumberToObject(root, property.name().c_str(),
                                        property.value<int>());
                break;
            case kPropertyTypeNumber:
                cJSON_AddNumberToObject(root, property.name().c_str(),
                                        property.value<double>());
                break;
            case kPropertyTypeString:
            default:
                cJSON_AddStringToObject(root, property.name().c_str(),
                                        property.value<std::string>().c_str());
                break;
        }
    }
    return root;
}

// mcp.register(name, spec)
// spec = { description = "...", params = { {name=,type=,default=}, ... },
//          handler = function(args) return "文本" end }
// 注册后的工具对模型可见（名字可以自己起前缀，比如 self.pc.exec），
// 执行时回到 Lua 里跑 handler，所以工具升级只要换 Lua 文件，不用 OTA。
int l_mcp_register(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);

    std::string description;
    if (lua_getfield(L, 2, "description") == LUA_TSTRING) {
        description = lua_tostring(L, -1);
    }
    lua_pop(L, 1);

    if (lua_getfield(L, 2, "handler") != LUA_TFUNCTION) {
        lua_pop(L, 1);
        PushError(L, "spec.handler 必须是函数");
        return 2;
    }
    lua_pop(L, 1);

    PropertyList properties;
    if (lua_getfield(L, 2, "params") == LUA_TTABLE) {
        BuildPropertyList(L, lua_gettop(L), &properties);
    }
    lua_pop(L, 1);

    std::string tool_name = name;
    McpServer::GetInstance().AddTool(
        tool_name, description, properties,
        [tool_name](const PropertyList& values) -> ToolResult {
            LuaEngine& engine = LuaEngine::GetInstance();
            if (!engine.started()) {
                return std::unexpected("lua engine is not running");
            }
            if (engine.IsOnLuaTask()) {
                // 自己调自己：排队等自己必然死锁，直接回错
                return std::unexpected("dynamic tool cannot be invoked from the lua task; "
                                       "call the underlying function directly");
            }
            cJSON* args = PropertyListToJson(values);
            if (args == nullptr) {
                return std::unexpected("failed to build tool arguments");
            }
            char* serialized = cJSON_PrintUnformatted(args);
            cJSON_Delete(args);
            if (serialized == nullptr) {
                return std::unexpected("failed to serialize tool arguments");
            }
            std::string payload = tool_name + "\n" + serialized;
            cJSON_free(serialized);

            auto result = engine.CallGlobal("__agent_dyn_mcp_invoke", payload, 25000);
            if (!result.ok) {
                return std::unexpected(result.error);
            }
            if (result.output.empty()) {
                return std::string("(done)");
            }
            return result.output;
        });

    lua_pushboolean(L, 1);
    return 1;
}

int l_mcp_unregister(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    McpServer::GetInstance().RemoveTool(name);
    lua_pushboolean(L, 1);
    return 1;
}

// ---------------- json ----------------

int l_json_encode(lua_State* L) {
    cJSON* item = ToCJson(L, 1);
    std::string text = SerializeCJson(item, false);
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

int l_json_decode(lua_State* L) {
    size_t len = 0;
    const char* text = luaL_checklstring(L, 1, &len);
    cJSON* item = cJSON_ParseWithLength(text, len);
    if (item == nullptr) {
        PushError(L, "invalid json");
        return 2;
    }
    PushCJson(L, item);
    cJSON_Delete(item);
    return 1;
}

// ---------------- agent ----------------

// 在同一 VM 内执行一段代码（不走队列，避免自我死锁）
int l_agent_exec(lua_State* L) {
    size_t len = 0;
    const char* code = luaL_checklstring(L, 1, &len);
    const char* name = luaL_optstring(L, 2, "=<inline>");
    int base = lua_gettop(L);
    if (luaL_loadbufferx(L, code, len, name, "t") != LUA_OK) {
        return lua_error(L);
    }
    if (lua_pcall(L, 0, LUA_MULTRET, 0) != LUA_OK) {
        return lua_error(L);
    }
    // 把 chunk 的返回值原样带回（最多取一个）
    int results = lua_gettop(L) - base;
    if (results <= 0) {
        lua_pushboolean(L, 1);
        return 1;
    }
    return 1;
}

void Register(lua_State* L, const char* name, lua_CFunction fn) {
    lua_pushcfunction(L, fn);
    lua_setglobal(L, name);
}

}  // namespace

// LuaEngine 的绑定安装：三个全局库 + 一个 agent 表
void LuaEngine::InstallBindings() {
    lua_State* L = LS();

    static const luaL_Reg sys_fns[] = {
        {"log", l_sys_log},
        {"reboot", l_sys_reboot},
        {"delay", l_sys_delay},
        {"info", l_sys_info},
        {"filesystem", l_sys_filesystem},
        {"mod_autostart_enabled", l_sys_mod_autostart},
        {"cue", l_sys_cue},
        {nullptr, nullptr},
    };
    static const luaL_Reg fs_fns[] = {
        {"read", l_fs_read},
        {"write", l_fs_write},
        {"append", l_fs_append},
        {"list", l_fs_list},
        {"exists", l_fs_exists},
        {"isdir", l_fs_isdir},
        {"remove", l_fs_remove},
        {"mkdir", l_fs_mkdir},
        {"size", l_fs_size},
        {nullptr, nullptr},
    };
    static const luaL_Reg ui_fns[] = {
        {"status", l_ui_status},
        {"notify", l_ui_notify},
        {"message", l_ui_message},
        {"emotion", l_ui_emotion},
        {"clear", l_ui_clear},
        {"begin", l_ui_begin},
        {"finish", l_ui_finish},
        {"fill", l_ui_fill},
        {"pixel", l_ui_pixel},
        {"rect", l_ui_rect},
        {"text", l_ui_text},
        {"flush", l_ui_flush},
        {"size", l_ui_size},
        {"bind_button", l_ui_bind_button},
        {"unbind_button", l_ui_unbind_button},
        {nullptr, nullptr},
    };
    static const luaL_Reg gpio_fns[] = {
        {"mode", l_gpio_mode},
        {"write", l_gpio_write},
        {"read", l_gpio_read},
        {"scan", l_gpio_scan},
        {"toggle", l_gpio_toggle},
        {"pulse", l_gpio_pulse},
        {"adc", l_gpio_adc},
        {nullptr, nullptr},
    };
    static const luaL_Reg net_fns[] = {
        {"http", l_net_http},
        {"insecure", l_net_insecure},
        {"probe", l_net_probe},
        {"dns", l_net_dns},
        {"node_call", l_net_node_call},
        {"discover", l_net_discover},
        {nullptr, nullptr},
    };
    static const luaL_Reg mcp_fns[] = {
        {"list", l_mcp_list},
        {"call", l_mcp_call},
        {"register", l_mcp_register},
        {"unregister", l_mcp_unregister},
        {nullptr, nullptr},
    };
    static const luaL_Reg json_fns[] = {
        {"encode", l_json_encode},
        {"decode", l_json_decode},
        {nullptr, nullptr},
    };

    luaL_newlib(L, sys_fns);
    lua_setglobal(L, "sys");
    luaL_newlib(L, fs_fns);
    lua_setglobal(L, "fs");
    luaL_newlib(L, ui_fns);
    lua_setglobal(L, "ui");
    luaL_newlib(L, gpio_fns);
    lua_setglobal(L, "gpio");
    luaL_newlib(L, net_fns);
    lua_setglobal(L, "net");
    luaL_newlib(L, mcp_fns);
    lua_setglobal(L, "mcp");
    luaL_newlib(L, json_fns);
    lua_setglobal(L, "json");

    lua_newtable(L);
    Register(L, "agent_exec", l_agent_exec);
    lua_getglobal(L, "agent_exec");
    lua_setfield(L, -2, "exec");
    lua_setglobal(L, "agent");

    // v2 系统调用组：sys.exec/eval/tools/which/millis、rt.fs/rt.prompt/rt.boot_pending、net.download
    agent::OpenV2(L);
}
