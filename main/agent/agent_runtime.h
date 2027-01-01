#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include "sdkconfig.h"

namespace agent {

struct SpaceInfo {
    bool mounted = false;
    size_t total = 0;
    size_t used = 0;
    size_t free_bytes = 0;
};

class Runtime {
public:
    static Runtime& Get();
    void Mount();
    bool Mounted(const char* base) const;
    SpaceInfo Space(const char* base) const;
    bool SeedIfNeeded(bool force = false);
    bool PendingUpgrade() const;
    int OtaApply(const std::string& path, bool reboot_after, std::string* err);
    void MarkAppValid();
    std::string SummaryJson() const;

    // 系统提示词（/sys/prompt.lua，agent 不可直接读，只由 C 注入到 MCP 描述）
    // 文件是 Lua 文本：以 -- 开头的行当注释剥掉，其余原样返回
    std::string Prompt();

    // /sys/boot.lsh 存在且未 ack（/sys/boot.done 未生成）→ 有开机命令待 agent 主动取回
    bool BootScriptPending() const;

private:
    struct MountPoint {
        const char* base;
        const char* label;
        bool ok;
    };
    MountPoint mounts_[3] = {
        {"/runtime", CONFIG_AGENT_RUNTIME_PARTITION_LABEL, false},
        {"/sys", CONFIG_AGENT_SYS_PARTITION_LABEL, false},
        {"/data", CONFIG_AGENT_DATA_PARTITION_LABEL, false},
    };
    bool mounted_ = false;
};

#define AGENT_DIR_RUNTIME "/runtime"
#define AGENT_DIR_TOOLS "/runtime/tools"
#define AGENT_DIR_LIB "/runtime/lib"
#define AGENT_DIR_SKILLS "/runtime/skills"
#define AGENT_DIR_MODS "/runtime/mods"
#define AGENT_DIR_DISPLAY "/runtime/display"
#define AGENT_DIR_CACHE "/runtime/cache"
#define AGENT_DIR_SYS "/sys"
#define AGENT_DIR_STAGING "/sys/staging"
#define AGENT_DIR_DATA "/data"

}  // namespace agent
