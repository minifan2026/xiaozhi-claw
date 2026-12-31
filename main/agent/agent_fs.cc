#include "agent_fs.h"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "esp_log.h"
#include "esp_partition.h"
#include "esp_spiffs.h"
#include "sdkconfig.h"

static const char* TAG = "AgentFs";

#ifndef CONFIG_AGENT_WS_PARTITION_LABEL
#define CONFIG_AGENT_WS_PARTITION_LABEL "agent"
#endif

namespace {
constexpr size_t kMaxPath = 200;
constexpr size_t kRamLimit = 512 * 1024;
}  // namespace

AgentFs& AgentFs::GetInstance() {
    static AgentFs instance;
    return instance;
}

std::string AgentFs::Resolve(const std::string& virtual_path) const {
    if (virtual_path.empty()) {
        return {};
    }
    std::string p = virtual_path;
    if (p[0] != '/') {
        p.insert(p.begin(), '/');
    }
    std::string out;
    out.reserve(p.size());
    size_t i = 0;
    while (i < p.size()) {
        char c = p[i];
        if (c == '\\') {
            c = '/';
        }
        if (c == '/') {
            // 折叠重复斜杠
            if (!out.empty() && out.back() == '/') {
                ++i;
                continue;
            }
            out.push_back('/');
            ++i;
            continue;
        }
        // 收集一段
        size_t start = i;
        while (i < p.size() && p[i] != '/' && p[i] != '\\') {
            ++i;
        }
        std::string seg = p.substr(start, i - start);
        if (seg == "..") {
            ESP_LOGW(TAG, "reject path traversal: %s", virtual_path.c_str());
            return {};
        }
        if (seg == ".") {
            continue;
        }
        out += seg;
    }
    if (out.size() > 1 && out.back() == '/') {
        out.pop_back();
    }
    if (out.size() > kMaxPath) {
        return {};
    }
    return out;
}

std::string AgentFs::FullPath(const std::string& virtual_path) const {
    return std::string(Root()) + virtual_path;
}

bool AgentFs::Mount() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (mounted_) {
        return persistent_;
    }

    const esp_partition_t* part = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, CONFIG_AGENT_WS_PARTITION_LABEL);

    esp_vfs_spiffs_conf_t conf = {
        .base_path = Root(),
        .partition_label = CONFIG_AGENT_WS_PARTITION_LABEL,
        .max_files = 8,
        .format_if_mount_failed = true,
    };
    esp_err_t err = (part != nullptr) ? esp_vfs_spiffs_register(&conf) : ESP_ERR_NOT_FOUND;
    if (err == ESP_OK) {
        persistent_ = true;
    } else {
        ESP_LOGW(TAG,
                 "partition '%s' unavailable (%s), falling back to RAMFS. "
                 "见 partitions/v2/16m_agent.csv",
                 CONFIG_AGENT_WS_PARTITION_LABEL, esp_err_to_name(err));
        persistent_ = false;
    }
    mounted_ = true;

    // 基础目录树
    for (const char* dir : {"/lib", "/skills", "/mods", "/bin", "/var", "/var/log", "/tmp"}) {
        std::string real = FullPath(dir);
        if (persistent_) {
            mkdir(real.c_str(), 0775);
        } else {
            ram_dirs_[dir] = true;
        }
    }
    ESP_LOGI(TAG, "workspace ready at %s (%s)", Root(), persistent_ ? "spiffs" : "ramfs");
    return persistent_;
}

bool AgentFs::Exists(const std::string& virtual_path) {
    std::string p = Resolve(virtual_path);
    if (p.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!persistent_) {
        return ram_files_.count(p) > 0 || ram_dirs_.count(p) > 0;
    }
    struct stat st;
    return stat(FullPath(p).c_str(), &st) == 0;
}

bool AgentFs::IsDir(const std::string& virtual_path) {
    std::string p = Resolve(virtual_path);
    if (p.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!persistent_) {
        return ram_dirs_.count(p) > 0;
    }
    struct stat st;
    if (stat(FullPath(p).c_str(), &st) != 0) {
        return false;
    }
    return S_ISDIR(st.st_mode);
}

bool AgentFs::ReadFile(const std::string& virtual_path, std::string* out) {
    std::string p = Resolve(virtual_path);
    if (p.empty() || out == nullptr) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!persistent_) {
        auto it = ram_files_.find(p);
        if (it == ram_files_.end()) {
            return false;
        }
        *out = it->second;
        return true;
    }
    FILE* f = fopen(FullPath(p).c_str(), "rb");
    if (f == nullptr) {
        return false;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    if (size < 0) {
        fclose(f);
        return false;
    }
    fseek(f, 0, SEEK_SET);
    out->resize(static_cast<size_t>(size));
    size_t read = size > 0 ? fread(&(*out)[0], 1, static_cast<size_t>(size), f) : 0;
    fclose(f);
    out->resize(read);
    return true;
}

bool AgentFs::WriteFile(const std::string& virtual_path, const std::string& data) {
    std::string p = Resolve(virtual_path);
    if (p.empty()) {
        return false;
    }
    // 自动补父目录
    size_t slash = p.find_last_of('/');
    if (slash != std::string::npos && slash > 0) {
        Mkdirs(p.substr(0, slash));
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!persistent_) {
        size_t old = ram_files_.count(p) ? ram_files_[p].size() : 0;
        if (ram_used_ + data.size() - old > kRamLimit) {
            ESP_LOGE(TAG, "ramfs full");
            return false;
        }
        ram_used_ = ram_used_ + data.size() - old;
        ram_files_[p] = data;
        return true;
    }
    FILE* f = fopen(FullPath(p).c_str(), "wb");
    if (f == nullptr) {
        return false;
    }
    bool ok = data.empty() || fwrite(data.data(), 1, data.size(), f) == data.size();
    fclose(f);
    return ok;
}

bool AgentFs::AppendFile(const std::string& virtual_path, const std::string& data) {
    std::string p = Resolve(virtual_path);
    if (p.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!persistent_) {
        if (ram_used_ + data.size() > kRamLimit) {
            return false;
        }
        ram_used_ += data.size();
        ram_files_[p] += data;
        return true;
    }
    FILE* f = fopen(FullPath(p).c_str(), "ab");
    if (f == nullptr) {
        return false;
    }
    bool ok = data.empty() || fwrite(data.data(), 1, data.size(), f) == data.size();
    fclose(f);
    return ok;
}

bool AgentFs::Remove(const std::string& virtual_path) {
    std::string p = Resolve(virtual_path);
    if (p.empty() || p == "/") {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!persistent_) {
        auto fit = ram_files_.find(p);
        if (fit != ram_files_.end()) {
            ram_used_ -= fit->second.size();
            ram_files_.erase(fit);
            return true;
        }
        return ram_dirs_.erase(p) > 0;
    }
    return unlink(FullPath(p).c_str()) == 0 || rmdir(FullPath(p).c_str()) == 0;
}

bool AgentFs::Mkdir(const std::string& virtual_path) {
    std::string p = Resolve(virtual_path);
    if (p.empty()) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!persistent_) {
        ram_dirs_[p] = true;
        return true;
    }
    return mkdir(FullPath(p).c_str(), 0775) == 0;
}

bool AgentFs::Mkdirs(const std::string& virtual_path) {
    std::string p = Resolve(virtual_path);
    if (p.empty()) {
        return false;
    }
    std::string cur;
    for (size_t i = 1; i <= p.size(); ++i) {
        if (i == p.size() || p[i] == '/') {
            cur = p.substr(0, i);
            Mkdir(cur);
        }
    }
    return true;
}

std::vector<std::string> AgentFs::List(const std::string& virtual_path) {
    std::vector<std::string> result;
    std::string p = Resolve(virtual_path);
    if (p.empty()) {
        return result;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!persistent_) {
        for (const auto& kv : ram_files_) {
            if (kv.first.rfind(p + "/", 0) == 0 &&
                kv.first.find('/', p.size() + 1) == std::string::npos) {
                result.push_back(kv.first.substr(p.size() + 1));
            }
        }
        for (const auto& kv : ram_dirs_) {
            if (kv.first.rfind(p + "/", 0) == 0 &&
                kv.first.find('/', p.size() + 1) == std::string::npos) {
                result.push_back(kv.first.substr(p.size() + 1));
            }
        }
        std::sort(result.begin(), result.end());
        return result;
    }
    DIR* dir = opendir(FullPath(p).c_str());
    if (dir == nullptr) {
        return result;
    }
    struct dirent* ent = nullptr;
    while ((ent = readdir(dir)) != nullptr) {
        std::string name = ent->d_name;
        if (name == "." || name == "..") {
            continue;
        }
        result.push_back(name);
    }
    closedir(dir);
    std::sort(result.begin(), result.end());
    return result;
}

size_t AgentFs::Size(const std::string& virtual_path) {
    std::string p = Resolve(virtual_path);
    if (p.empty()) {
        return 0;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (!persistent_) {
        auto it = ram_files_.find(p);
        return it == ram_files_.end() ? 0 : it->second.size();
    }
    struct stat st;
    if (stat(FullPath(p).c_str(), &st) != 0) {
        return 0;
    }
    return static_cast<size_t>(st.st_size);
}

void AgentFs::Usage(size_t* used, size_t* total) {
    size_t u = 0, t = 0;
    std::lock_guard<std::mutex> lock(mutex_);
    if (persistent_) {
        size_t total_bytes = 0, used_bytes = 0;
        if (esp_spiffs_info(CONFIG_AGENT_WS_PARTITION_LABEL, &total_bytes, &used_bytes) == ESP_OK) {
            t = total_bytes;
            u = used_bytes;
        }
    } else {
        u = ram_used_;
        t = kRamLimit;
    }
    if (used != nullptr) {
        *used = u;
    }
    if (total != nullptr) {
        *total = t;
    }
}
