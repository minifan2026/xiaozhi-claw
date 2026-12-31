#include "agent.h"

#include <esp_log.h>

#include "agent_fs.h"
#include "agent_scripts.h"

static const char* TAG = "Agent";

// 内置脚本版本：改了 scripts/ 下的内容就把它加一，
// 下次启动会把新版脚本写到工作区（只覆盖内置文件，不碰用户新增的）。
static const char* kScriptVersion = "0.2.0";

Agent& Agent::GetInstance() {
    static Agent instance;
    return instance;
}

void Agent::Initialize() {
    if (ready_) {
        return;
    }
    ESP_LOGI(TAG, "booting agent runtime");

    AgentFs::GetInstance().Mount();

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

    // mod 的画面由 Lua 任务自己按 5Hz 驱动，不额外开 timer
    LuaEngine::GetInstance().SetTick("agent_mod_tick", 200);

    auto boot = LuaEngine::GetInstance().CallGlobal("agent_boot");
    if (!boot.ok) {
        ESP_LOGW(TAG, "agent_boot reported: %s", boot.error.c_str());
    }

    RegisterMcpTools();
    ready_ = true;
    ESP_LOGI(TAG, "agent ready");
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
