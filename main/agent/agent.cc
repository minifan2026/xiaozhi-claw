#include "agent.h"

#include <esp_log.h>

#include "agent_cache.h"
#include "agent_engine.h"
#include "agent_node.h"
#include "agent_startup.h"
#include "agent_fs.h"
#include "agent_runtime.h"
#include "agent_scripts.h"

static const char* TAG = "Agent";

// 内置脚本版本：改了 scripts/ 下的内容就把它加一，
// 下次启动会把新版脚本写到工作区（只覆盖内置文件，不碰用户新增的）。
static const char* kScriptVersion = "0.2.3";

Agent& Agent::GetInstance() {
    static Agent instance;
    return instance;
}

void Agent::Initialize() {
    if (ready_) {
        return;
    }
    ESP_LOGI(TAG, "booting agent runtime v2");

    // v1 工作区 /agent：技能、插件、公共库仍在这里
    AgentFs::GetInstance().Mount();

    // v2 运行时分分区：/runtime（Lua 世界） /sys（升级暂存） /data
    agent::Runtime::Get().Mount();
    agent::Runtime::Get().SeedIfNeeded();
    agent::cache::Configure(CONFIG_AGENT_CACHE_ENABLE,
                            (size_t)CONFIG_AGENT_CACHE_RESERVE_KB * 1024);

    if (!LuaEngine::GetInstance().Start()) {
        ESP_LOGE(TAG, "lua engine failed to start, agent disabled");
        return;
    }
    EnsureScripts();

    auto core = LuaEngine::GetInstance().ExecFile("/lib/agent_core.lua");
    if (!core.ok) {
        ESP_LOGE(TAG, "agent_core load failed: %s", core.error.c_str());
        return;
    }
    auto shell = LuaEngine::GetInstance().ExecFile("/lib/agent_shell.lua");
    if (!shell.ok) {
        ESP_LOGE(TAG, "agent_shell load failed: %s", shell.error.c_str());
        return;
    }

    // v2 调度器：接管 agent_shell（tools 优先，未命中回落到旧命令集）
    auto rt = LuaEngine::GetInstance().Exec("sys.exec(\x27/runtime/shell.lua\x27)",
                                            "=boot_runtime", 15000);
    if (!rt.ok) {
        ESP_LOGW(TAG, "runtime shell load failed: %s", rt.error.c_str());
    } else {
        ESP_LOGI(TAG, "runtime shell online: %s", rt.output.c_str());
    }

    // 开机 STARTUP：C 写系统事实 → /sys/startup.lua 决定挂哪个屏、做什么
    agent::StartupOnce();

    // 节点模式：/data/node.conf 写了 mode=on 才起 UDP 服务（裸板专用镜像用它被远程调度）
    agent::AgentNode::StartIfEnabled();

    // mod 的画面由 Lua 任务自己按 5Hz 驱动，不额外开 timer
    LuaEngine::GetInstance().SetTick("agent_mod_tick", 200);

    auto boot = LuaEngine::GetInstance().CallGlobal("agent_boot");
    if (!boot.ok) {
        ESP_LOGW(TAG, "agent_boot reported: %s", boot.error.c_str());
    }

    RegisterMcpTools();
    ready_ = true;

#if CONFIG_AGENT_SELFTEST_ENABLE
    RunSelftestOnce();
#endif

    // 起完了才取消回滚：新固件在此之前死掉，bootloader 会自动回到旧分区
    agent::Runtime::Get().MarkAppValid();
    ESP_LOGI(TAG, "agent ready (runtime=%s)",
             agent::Runtime::Get().Mounted(AGENT_DIR_RUNTIME) ? "spiffs" : "none");
}

// 首次启动跑一遍 /runtime/tools/selftest.lua，结果直接打到串口。
// 跑完写 /data/selftest.done，之后不再自动跑（想再跑：shell 里敲 selftest）。
void Agent::RunSelftestOnce() {
    if (agent::Runtime::Get().Mounted(AGENT_DIR_DATA)) {
        FILE* done = fopen("/data/selftest.done", "rb");
        if (done != nullptr) {
            fclose(done);
            ESP_LOGI(TAG, "selftest: already done (rm /data/selftest.done to rerun)");
            return;
        }
    }
    ESP_LOGI(TAG, "selftest: running /runtime/tools/selftest.lua");
    auto r = LuaEngine::GetInstance().Exec("sys.exec('/runtime/tools/selftest.lua')",
                                           "=selftest", 30000);
    if (!r.ok) {
        ESP_LOGW(TAG, "selftest failed: %s", r.error.c_str());
    } else {
        ESP_LOGI(TAG, "selftest begin");
        ESP_LOGI(TAG, "%s", r.output.c_str());
        ESP_LOGI(TAG, "selftest end");
    }
    if (r.ok && agent::Runtime::Get().Mounted(AGENT_DIR_DATA)) {
        FILE* f = fopen("/data/selftest.done", "wb");
        if (f != nullptr) {
            fputs("1\n", f);
            fclose(f);
        }
    }
}

void Agent::EnsureScripts() {
    AgentFs& fs = AgentFs::GetInstance();

    std::string marker;
    bool need_update = !fs.ReadFile("/var/scripts.version", &marker) ||
                       marker != kScriptVersion;

    struct Script {
        const char* path;
        const char* content;
    };
    const Script scripts[] = {
        {"/lib/agent_core.lua", kAgentCoreLua},
        {"/lib/agent_shell.lua", kAgentShellLua},
        {"/lib/mcp_remote.lua", kMcpRemoteLua},
        {"/skills/sysmon.skill.lua", kSkillSysmonLua},
        {"/mods/console.mod.lua", kModConsoleLua},
    };

    for (const auto& script : scripts) {
        if (need_update || !fs.Exists(script.path)) {
            fs.WriteFile(script.path, script.content);
        }
    }
    if (need_update) {
        fs.WriteFile("/var/scripts.version", kScriptVersion);
        ESP_LOGI(TAG, "agent scripts updated to %s", kScriptVersion);
    }
}

LuaEngine::Result Agent::Exec(const std::string& code, int timeout_ms) {
    return LuaEngine::GetInstance().Exec(code, "=<agent.exec>", timeout_ms);
}

LuaEngine::Result Agent::Shell(const std::string& line, int timeout_ms) {
    return LuaEngine::GetInstance().CallGlobal("agent_shell", line, timeout_ms);
}

std::string Agent::SkillsJson() {
    auto r = LuaEngine::GetInstance().CallGlobal("agent_skills_json");
    return r.ok ? r.output : std::string("[]");
}

std::string Agent::ModsJson() {
    auto r = LuaEngine::GetInstance().CallGlobal("agent_mods_json");
    return r.ok ? r.output : std::string("[]");
}

LuaEngine::Result Agent::RunSkill(const std::string& name, const std::string& args_json) {
    return LuaEngine::GetInstance().CallGlobal("__agent_skill_run_bridge",
                                               name + "\n" + args_json, 30000);
}

LuaEngine::Result Agent::ModAction(const std::string& action, const std::string& name) {
    std::string command = "mod " + action;
    if (!name.empty()) {
        command += " " + name;
    }
    return Shell(command);
}