// agent_node.cc —— 节点模式实现（UDP 文本协议 + 直接操作 GPIO）
#include "agent/agent_node.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "agent/agent_fs.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_rom_sys.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

namespace agent {
namespace {

const char* TAG = "AgentNode";

int g_port = 8899;
std::string g_key = "xiaozhi";
std::string g_name = "xiaozhi-node";
volatile bool g_run = false;
TaskHandle_t g_task = nullptr;
int g_sock = -1;
adc_oneshot_unit_handle_t g_adc[2] = {nullptr, nullptr};

bool PinOk(int pin) {
    return pin >= 0 && pin < GPIO_NUM_MAX &&
           GPIO_IS_VALID_GPIO(static_cast<gpio_num_t>(pin));
}

std::string ReadConfValue(const char* key) {
    std::string data;
    if (!::AgentFs::GetInstance().ReadFile("/data/node.conf", &data)) return {};
    size_t pos = 0;
    while (pos < data.size()) {
        size_t end = data.find('\n', pos);
        if (end == std::string::npos) end = data.size();
        std::string line = data.substr(pos, end - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind(key, 0) == 0) {
            size_t eq = line.find('=');
            if (eq != std::string::npos) return line.substr(eq + 1);
        }
        pos = end + 1;
    }
    return {};
}

int AdcRead(int channel) {
    int unit_idx = channel / 10;
    int chan = channel % 10;
    if (unit_idx < 0 || unit_idx > 1) return -1;
    if (g_adc[unit_idx] == nullptr) {
        adc_oneshot_unit_init_cfg_t init_cfg = {};
        init_cfg.unit_id = (unit_idx == 0) ? ADC_UNIT_1 : ADC_UNIT_2;
        if (adc_oneshot_new_unit(&init_cfg, &g_adc[unit_idx]) != ESP_OK) return -1;
    }
    adc_oneshot_chan_cfg_t chan_cfg = {};
    chan_cfg.atten = ADC_ATTEN_DB_12;
    chan_cfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    if (adc_oneshot_config_channel(g_adc[unit_idx], static_cast<adc_channel_t>(chan), &chan_cfg) !=
        ESP_OK) {
        return -1;
    }
    int raw = -1;
    if (adc_oneshot_read(g_adc[unit_idx], static_cast<adc_channel_t>(chan), &raw) != ESP_OK) {
        return -1;
    }
    return raw;
}

std::string InfoLine() {
    char ip[32] = "-";
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0) {
        struct sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = inet_addr("8.8.8.8");
        addr.sin_port = htons(53);
        if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) == 0) {
            struct sockaddr_in local = {};
            socklen_t len = sizeof(local);
            if (getsockname(fd, reinterpret_cast<struct sockaddr*>(&local), &len) == 0) {
                inet_ntoa_r(local.sin_addr, ip, sizeof(ip));
            }
        }
        close(fd);
    }
    char buf[192];
    snprintf(buf, sizeof(buf), "name=%s port=%d ip=%s auth=%s", g_name.c_str(), g_port, ip,
             g_key.empty() ? "off" : "on");
    return buf;
}

std::string HandleCommand(const std::string& line) {
    if (line.rfind("XZ1 ", 0) != 0) return "ERR bad-frame";
    size_t p = 4;
    size_t sp = line.find(' ', p);
    std::string token = (sp == std::string::npos) ? line.substr(p) : line.substr(p, sp - p);
    if (!g_key.empty() && token != g_key) return "ERR auth";
    if (sp == std::string::npos) return "ERR no-op";
    p = sp + 1;
    sp = line.find(' ', p);
    std::string op = (sp == std::string::npos) ? line.substr(p) : line.substr(p, sp - p);
    std::string rest = (sp == std::string::npos) ? "" : line.substr(sp + 1);

    if (op == "i") return "OK " + InfoLine();

    if (op == "a") {
        int ch = atoi(rest.c_str());
        int raw = AdcRead(ch);
        if (raw < 0) return "ERR adc";
        char buf[32];
        snprintf(buf, sizeof(buf), "OK %d", raw);
        return buf;
    }

    int pin = atoi(rest.c_str());
    if (!PinOk(pin)) return "ERR pin";
    auto g = static_cast<gpio_num_t>(pin);

    if (op == "m") {
        size_t sp2 = rest.find(' ');
        std::string mode = (sp2 == std::string::npos) ? "in" : rest.substr(sp2 + 1);
        gpio_config_t cfg = {};
        cfg.pin_bit_mask = 1ULL << pin;
        cfg.intr_type = GPIO_INTR_DISABLE;
        if (mode == "out") {
            cfg.mode = GPIO_MODE_OUTPUT;
        } else if (mode == "out_od") {
            cfg.mode = GPIO_MODE_INPUT_OUTPUT_OD;
            cfg.pull_up_en = GPIO_PULLUP_ENABLE;
        } else if (mode == "in_pullup") {
            cfg.mode = GPIO_MODE_INPUT;
            cfg.pull_up_en = GPIO_PULLUP_ENABLE;
        } else if (mode == "in_pulldown") {
            cfg.mode = GPIO_MODE_INPUT;
            cfg.pull_down_en = GPIO_PULLDOWN_ENABLE;
        } else {
            cfg.mode = GPIO_MODE_INPUT;
        }
        if (gpio_config(&cfg) != ESP_OK) return "ERR cfg";
        return "OK mode " + mode;
    }
    if (op == "w") {
        size_t sp2 = rest.find(' ');
        int level = (sp2 == std::string::npos) ? 0 : atoi(rest.c_str() + sp2 + 1);
        gpio_set_direction(g, GPIO_MODE_OUTPUT);
        if (gpio_set_level(g, level ? 1 : 0) != ESP_OK) return "ERR write";
        char buf[32];
        snprintf(buf, sizeof(buf), "OK %d", level ? 1 : 0);
        return buf;
    }
    if (op == "r") {
        char buf[32];
        snprintf(buf, sizeof(buf), "OK %d", gpio_get_level(g));
        return buf;
    }
    if (op == "t") {
        gpio_set_direction(g, GPIO_MODE_OUTPUT);
        int level = gpio_get_level(g) ? 0 : 1;
        gpio_set_level(g, level);
        char buf[32];
        snprintf(buf, sizeof(buf), "OK %d", level);
        return buf;
    }
    if (op == "p") {
        size_t sp2 = rest.find(' ');
        int us = (sp2 == std::string::npos) ? 1000 : atoi(rest.c_str() + sp2 + 1);
        if (us <= 0) us = 1000;
        gpio_set_direction(g, GPIO_MODE_OUTPUT);
        gpio_set_level(g, 1);
        esp_rom_delay_us(static_cast<uint32_t>(us));
        gpio_set_level(g, 0);
        return "OK pulse";
    }
    return "ERR unknown-op";
}

void NodeTask(void*) {
    struct sockaddr_in bind_addr = {};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_addr.sin_port = htons(g_port);

    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock < 0) {
        ESP_LOGE(TAG, "socket create failed");
        g_run = false;
        vTaskDelete(nullptr);
        return;
    }
    int opt = 1;
    setsockopt(g_sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    if (bind(g_sock, reinterpret_cast<struct sockaddr*>(&bind_addr), sizeof(bind_addr)) != 0) {
        ESP_LOGE(TAG, "bind %d failed", g_port);
        close(g_sock);
        g_sock = -1;
        g_run = false;
        vTaskDelete(nullptr);
        return;
    }
    ESP_LOGI(TAG, "node listening udp/%d as %s auth=%s", g_port, g_name.c_str(),
             g_key.empty() ? "off" : "on");

    char buf[512];
    while (g_run) {
        struct sockaddr_in from = {};
        socklen_t from_len = sizeof(from);
        int n = recvfrom(g_sock, buf, sizeof(buf) - 1, 0,
                         reinterpret_cast<struct sockaddr*>(&from), &from_len);
        if (n <= 0) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        buf[n] = '\0';
        std::string line(buf);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();

        std::string reply;
        if (line == "XZD") {
            char r[128];
            snprintf(r, sizeof(r), "XZN %s %d esp32s3", g_name.c_str(), g_port);
            reply = r;
        } else {
            reply = HandleCommand(line);
        }
        sendto(g_sock, reply.c_str(), reply.size(), 0,
               reinterpret_cast<struct sockaddr*>(&from), from_len);
    }
    close(g_sock);
    g_sock = -1;
    vTaskDelete(nullptr);
}

}  // namespace

void AgentNode::Start(int port, const std::string& key) {
    if (g_run) return;
    g_port = port > 0 ? port : 8899;
    g_key = key;
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char nm[32];
    snprintf(nm, sizeof(nm), "xz-%02X%02X%02X", mac[3], mac[4], mac[5]);
    std::string custom = ReadConfValue("name=");
    g_name = custom.empty() ? nm : custom;

    g_run = true;
    if (xTaskCreate(&NodeTask, "agent_node", 4096, nullptr, 4, &g_task) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        g_run = false;
    }
}

void AgentNode::Stop() {
    g_run = false;
    vTaskDelay(pdMS_TO_TICKS(120));
    g_task = nullptr;
}

bool AgentNode::running() { return g_run; }
int AgentNode::port() { return g_port; }
std::string AgentNode::name() { return g_name; }

void AgentNode::StartIfEnabled() {
    std::string flag = ReadConfValue("mode=");
#if defined(CONFIG_NODE_DEFAULT_ON)
    // 裸板专用镜像：没配过 /data/node.conf 的话直接按节点出厂
    if (flag.empty()) {
        FILE* f = fopen(kConfPath, "wb");
        if (f != nullptr) {
            const char* def = "mode=on\nport=8899\n";
            fwrite(def, 1, strlen(def), f);
            fclose(f);
        }
        flag = "on";
    }
#endif
    if (flag != "on" && flag != "node") return;   // 默认不开，裸板写 mode=on 才起
    std::string port_s = ReadConfValue("port=");
    std::string key = ReadConfValue("key=");
    int port = port_s.empty() ? 8899 : atoi(port_s.c_str());
    Start(port, key);
}

}  // namespace agent
