#include "agent_runtime.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_spiffs.h"   // ESP-IDF 5/6 的头名；esp_vfs_spiffs.h 是旧别名
#include "esp_system.h"

#if CONFIG_AGENT_EXT_SD_ENABLE
#include "driver/sdmmc_host.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#endif

// 内嵌脚本符号在全局作用域（agent_scripts.cc 生成），必须在这里 include，
// 否则在 namespace agent 里手写 extern 会造出 agent::kToolXxx 这种空符号
#include "agent_scripts.h"

namespace agent {

static const char* TAG = "agent_rt";

static constexpr const char* kSeedVersion = "2.3.1";

struct SeedFile {
    const char* path;
    const char* data;
    const size_t* len;
};

static const SeedFile kSeeds[] = {
    {"/runtime/shell.lua", kRuntimeShellLua, &kRuntimeShellLuaLen},
    {"/runtime/lib/mcp_remote.lua", kMcpRemoteLua, &kMcpRemoteLuaLen},
    {"/runtime/display/adapter.lua", kDisplayAdapterLua, &kDisplayAdapterLuaLen},
    {"/runtime/tools/ping.lua", kToolPingLua, &kToolPingLuaLen},
    {"/runtime/tools/ls.lua", kToolLsLua, &kToolLsLuaLen},
    {"/runtime/tools/cat.lua", kToolCatLua, &kToolCatLuaLen},
    {"/runtime/tools/upgrade.lua", kToolUpgradeLua, &kToolUpgradeLuaLen},
    {"/runtime/tools/disp.lua", kToolDispLua, &kToolDispLuaLen},
    {"/runtime/tools/mem.lua", kToolMemLua, &kToolMemLuaLen},
    {"/runtime/tools/install.lua", kToolInstallLua, &kToolInstallLuaLen},
    {"/runtime/tools/snd.lua", kToolSndLua, &kToolSndLuaLen},
    {"/runtime/tools/img.lua", kToolImgLua, &kToolImgLuaLen},
    {"/runtime/tools/selftest.lua", kToolSelftestLua, &kToolSelftestLuaLen},
};

Runtime& Runtime::Get() {
    static Runtime rt;
    return rt;
}

static bool EnsureDir(const char* path) {
    if (mkdir(path, 0777) == 0) return true;
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool WriteWholeFile(const char* path, const void* data, size_t len) {
    FILE* f = fopen(path, "wb");
    if (f == nullptr) return false;
    size_t n = fwrite(data, 1, len, f);
    fclose(f);
    return n == len;
}

static bool PathExists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0;
}

// ---------------------------------------------------------------- 板外存储 /ext
// 引脚没法猜（板子差异太大），所以走 Kconfig，默认关闭。
// 挂上之后 /ext 就是一个普通路径：Lua 的 rt.fs / sys.install 都能直接读写。
#if CONFIG_AGENT_EXT_SD_ENABLE
static void MountExtStorage() {
    const int clk = CONFIG_AGENT_EXT_SD_CLK_PIN;
    const int cmd = CONFIG_AGENT_EXT_SD_CMD_PIN;
    const int d0 = CONFIG_AGENT_EXT_SD_D0_PIN;
    if (clk < 0 || cmd < 0 || d0 < 0) {
        ESP_LOGW(TAG, "/ext 未配置引脚（CLK/CMD/D0），跳过 SD 挂载");
        return;
    }

    esp_vfs_fat_sdmmc_mount_config_t mount_config = {};
    mount_config.format_if_mount_failed = false;
    mount_config.max_files = 4;
    mount_config.allocation_unit_size = 16 * 1024;

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.slot = SDMMC_HOST_SLOT_1;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = static_cast<gpio_num_t>(clk);
    slot.cmd = static_cast<gpio_num_t>(cmd);
    slot.d0 = static_cast<gpio_num_t>(d0);
    slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

    sdmmc_card_t* card = nullptr;
    esp_err_t err = esp_vfs_fat_sdmmc_mount(CONFIG_AGENT_EXT_SD_MOUNT_POINT, &host, &slot,
                                            &mount_config, &card);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "/ext 挂载失败: %s", esp_err_to_name(err));
        return;
    }
    ESP_LOGI(TAG, "/ext mounted (%s)", card != nullptr ? card->cid.name : "sd");
}
#endif

void Runtime::Mount() {
    if (mounted_) return;

    for (auto& m : mounts_) {
        esp_vfs_spiffs_conf_t conf = {};
        conf.base_path = m.base;
        conf.partition_label = m.label;
        conf.max_files = 4;
        conf.format_if_mount_failed = true;
        esp_err_t err = esp_vfs_spiffs_register(&conf);
        if (err != ESP_OK) {
            // 分区表里没留这个分区时不致命，Lua 侧看到 mounted=false
            ESP_LOGW(TAG, "spiffs %s (%s) not mounted: %s", m.base, m.label, esp_err_to_name(err));
            m.ok = false;
            continue;
        }
        m.ok = true;
        size_t total = 0, used = 0;
        esp_spiffs_info(m.label, &total, &used);
        ESP_LOGI(TAG, "%s mounted from %s: %u/%u KB", m.base, m.label,
                 (unsigned)(used / 1024), (unsigned)(total / 1024));
    }

    if (mounts_[0].ok) {
        EnsureDir(AGENT_DIR_RUNTIME);
        EnsureDir(AGENT_DIR_TOOLS);
        EnsureDir(AGENT_DIR_LIB);
        EnsureDir(AGENT_DIR_SKILLS);
        EnsureDir(AGENT_DIR_MODS);
        EnsureDir(AGENT_DIR_DISPLAY);
        EnsureDir(AGENT_DIR_CACHE);
        EnsureDir("/runtime/shell");  // .lsh 脚本（save/run/view 的地盘）
    }
    if (mounts_[1].ok) {
        EnsureDir(AGENT_DIR_SYS);
        EnsureDir(AGENT_DIR_STAGING);
    }
    if (mounts_[2].ok) {
        EnsureDir(AGENT_DIR_DATA);
        EnsureDir("/data/mem");  // notes.jsonl：本地环回记忆
    }

#if CONFIG_AGENT_EXT_SD_ENABLE
    MountExtStorage();
#endif

    mounted_ = true;
}

bool Runtime::Mounted(const char* base) const {
    if (base != nullptr && strcmp(base, "/ext") == 0) {
        // /ext 是板外 SD（Kconfig 打开才有），挂没挂上要看文件系统本身
        struct statvfs st = {};
        return statvfs("/ext", &st) == 0;
    }
    for (const auto& m : mounts_) {
        if (strcmp(m.base, base) == 0) return m.ok;
    }
    return false;
}

SpaceInfo Runtime::Space(const char* base) const {
    SpaceInfo info;
    for (const auto& m : mounts_) {
        if (strcmp(m.base, base) != 0) continue;
        if (!m.ok) return info;
        size_t total = 0, used = 0;
        if (esp_spiffs_info(m.label, &total, &used) != ESP_OK) return info;
        info.mounted = true;
        info.total = total;
        info.used = used;
        info.free_bytes = total > used ? total - used : 0;
        return info;
    }
    return info;
}

bool Runtime::SeedIfNeeded(bool force) {
    if (!mounts_[0].ok) return false;
    // 已经有播种过，但版本不同就补一遍：只补缺失的文件，已存在的不动（用户手改的保留）
    if (!force) {
        FILE* vf = fopen("/runtime/.seed_version", "rb");
        if (vf != nullptr) {
            char buf[32] = {0};
            size_t n = fread(buf, 1, sizeof(buf) - 1, vf);
            fclose(vf);
            buf[n] = '\0';
            if (strncmp(buf, kSeedVersion, strlen(kSeedVersion)) == 0) return false;
            ESP_LOGI(TAG, "seed version %s -> %s, topping up", buf, kSeedVersion);
        }
    }

    int written = 0, skipped = 0;
    for (const auto& s : kSeeds) {
        size_t len = s.len ? *s.len : 0;
        if (len == 0 || s.data == nullptr) {
            ESP_LOGW(TAG, "seed %s: empty symbol, skipped", s.path);
            skipped++;
            continue;
        }
        if (!force && PathExists(s.path)) {
            skipped++;
            continue;
        }
        if (WriteWholeFile(s.path, s.data, len)) written++;
        else {
            ESP_LOGE(TAG, "seed write failed: %s", s.path);
            skipped++;
        }
    }

    WriteWholeFile("/runtime/.seed_version", kSeedVersion, strlen(kSeedVersion));

    // 系统级文件由固件持有：内容与固件不一致就直接覆盖，避免升级后残留旧脚本。
    // （/runtime 下的用户脚本仍然只补缺失，不覆盖用户改动）
    auto seed_system_file = [](const char* path, const char* data, size_t len, const char* what) {
        if (data == nullptr || len == 0) return;
        bool same = false;
        FILE* f = fopen(path, "rb");
        if (f != nullptr) {
            std::string cur;
            char buf[512];
            size_t n;
            while ((n = fread(buf, 1, sizeof(buf), f)) > 0) cur.append(buf, n);
            fclose(f);
            same = (cur.size() == len && memcmp(cur.data(), data, len) == 0);
        }
        if (same) return;
        if (WriteWholeFile(path, data, len)) {
            ESP_LOGI(TAG, "seeded %s -> %s", what, path);
        }
    };

    // 提示词放在 /sys：agent 不能读源文件，只能由 rt.prompt()/self.sys.prompt 注入
    if (mounts_[1].ok) {
        seed_system_file(CONFIG_AGENT_PROMPT_PATH, kSysPromptLua, kSysPromptLuaLen, "system prompt");
    }
    // 系统 STARTUP 也放 /sys：agent 不可读不可写，只能由人手动改
    if (mounts_[1].ok) {
        seed_system_file("/sys/startup.lua", kSysStartupLua, kSysStartupLuaLen, "system startup");
    }

    ESP_LOGI(TAG, "seed done: %d written, %d skipped", written, skipped);
    return written > 0;
}

std::string Runtime::Prompt() {
    FILE* f = fopen(CONFIG_AGENT_PROMPT_PATH, "rb");
    if (f == nullptr) return std::string();
    std::string raw;
    char buf[256];
    while (true) {
        size_t n = fread(buf, 1, sizeof(buf), f);
        if (n == 0) break;
        raw.append(buf, n);
    }
    fclose(f);

    // 约定：C 只取 [[ ]] 之间的文本（文件形式上是合法 Lua，但不执行它）
    size_t open = raw.find("[[");
    if (open != std::string::npos) {
        size_t close = raw.rfind("]]");
        if (close != std::string::npos && close > open + 2) {
            std::string body = raw.substr(open + 2, close - open - 2);
            if (!body.empty() && body[0] == (char)0x0A) body.erase(0, 1);
            return body;
        }
    }

    // 兜底：没有 [[ ]] 时按行剥掉 -- 注释
    std::string out;
    size_t pos = 0;
    while (pos <= raw.size()) {
        size_t nl = raw.find('\n', pos);
        if (nl == std::string::npos) nl = raw.size();
        std::string line = raw.substr(pos, nl - pos);
        size_t s = line.find_first_not_of(" \t\r");
        bool is_comment = (s != std::string::npos) && (s + 1 < line.size()) &&
                          line[s] == '-' && line[s + 1] == '-';
        if (!is_comment) {
            out += line;
            out += '\n';
        }
        if (nl >= raw.size()) break;
        pos = nl + 1;
    }
    return out;
}

// 暂存区里出现 *.bin 就认为有待应用的升级包（真正的下载/校验在上层 Lua 做）
bool Runtime::PendingUpgrade() const {
    if (!Mounted(AGENT_DIR_SYS)) return false;
    DIR* d = opendir(AGENT_DIR_STAGING);
    if (d == nullptr) return false;
    bool found = false;
    struct dirent* e = nullptr;
    while ((e = readdir(d)) != nullptr) {
        size_t n = strlen(e->d_name);
        if (n > 4 && strcmp(e->d_name + n - 4, ".bin") == 0) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

bool Runtime::BootScriptPending() const {
    DIR* d = opendir(AGENT_DIR_STAGING);
    if (d == nullptr) return false;
    bool found = false;
    struct dirent* e = nullptr;
    while ((e = readdir(d)) != nullptr) {
        size_t n = strlen(e->d_name);
        if (n > 4 && strcmp(e->d_name + n - 4, ".bin") == 0) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

int Runtime::OtaApply(const std::string& path, bool reboot_after, std::string* err) {
    if (err) err->clear();
    if (path.rfind("/sys/", 0) != 0) {  // 只允许从暂存区升
        if (err) *err = "ota: only /sys/staging/*.bin is allowed";
        return -1;
    }
    const esp_partition_t* target = esp_ota_get_next_update_partition(nullptr);
    if (target == nullptr) {
        if (err) *err = "ota: no update partition";
        return -2;
    }

    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        if (err) *err = "ota: open failed";
        return -3;
    }

    static constexpr size_t kChunk = 4096;
    char* buf = static_cast<char*>(malloc(kChunk));
    if (buf == nullptr) {
        fclose(f);
        if (err) *err = "ota: no mem";
        return -4;
    }

    esp_ota_handle_t handle = 0;
    esp_err_t e = esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (e != ESP_OK) {
        free(buf);
        fclose(f);
        if (err) *err = std::string("ota: begin ") + esp_err_to_name(e);
        return -5;
    }

    size_t total = 0;
    while (true) {
        size_t n = fread(buf, 1, kChunk, f);
        if (n == 0) break;
        e = esp_ota_write(handle, buf, n);
        if (e != ESP_OK) {
            esp_ota_abort(handle);
            free(buf);
            fclose(f);
            if (err) *err = std::string("ota: write ") + esp_err_to_name(e);
            return -6;
        }
        total += n;
    }
    free(buf);
    fclose(f);

    e = esp_ota_end(handle);
    if (e != ESP_OK) {
        if (err) *err = std::string("ota: end ") + esp_err_to_name(e);
        return -7;
    }
    e = esp_ota_set_boot_partition(target);
    if (e != ESP_OK) {
        if (err) *err = std::string("ota: set_boot ") + esp_err_to_name(e);
        return -8;
    }
    ESP_LOGI(TAG, "ota applied %u bytes -> %s", (unsigned)total, target->label);
    if (reboot_after) {
        esp_restart();
    }
    return static_cast<int>(total);
}

void Runtime::MarkAppValid() {
    esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();
    ESP_LOGI(TAG, "mark app valid: %s", esp_err_to_name(e));
}

std::string Runtime::SummaryJson() const {
    const esp_app_desc_t* desc = esp_app_get_description();
    char out[512];
    char rt[96], sys[96], data[96];
    SpaceInfo a = Space("/runtime"), b = Space("/sys"), c = Space("/data");
    snprintf(rt, sizeof(rt), "{\"mounted\":%s,\"total\":%u,\"used\":%u}",
             a.mounted ? "true" : "false", (unsigned)a.total, (unsigned)a.used);
    snprintf(sys, sizeof(sys), "{\"mounted\":%s,\"total\":%u,\"used\":%u}",
             b.mounted ? "true" : "false", (unsigned)b.total, (unsigned)b.used);
    snprintf(data, sizeof(data), "{\"mounted\":%s,\"total\":%u,\"used\":%u}",
             c.mounted ? "true" : "false", (unsigned)c.total, (unsigned)c.used);
    snprintf(out, sizeof(out),
             "{\"version\":\"%s\",\"idf\":\"%s\",\"seed\":\"%s\",\"pending\":%s,"
             "\"runtime\":%s,\"sys\":%s,\"data\":%s}",
             desc ? desc->version : "?", desc ? desc->idf_ver : "?", kSeedVersion,
             PendingUpgrade() ? "true" : "false", rt, sys, data);
    return std::string(out);
}

}  // namespace agent