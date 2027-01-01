// agent.h —— 对外唯一入口
//
// 固件里的其它模块（main.cc、MCP 工具）只跟这个类打交道：
//   Agent::GetInstance().Initialize();
//   Agent::GetInstance().Shell("ls /skills");
//
// 内部实现拆成 engine（虚拟机）/ fs（工作区）/ ui（回显与接管）/ mcp（工具注册），
// 这样升级某一块不会牵动其它部分。

#pragma once

#include <string>

#include "agent_engine.h"

class Agent {
public:
    static Agent& GetInstance();

    // 挂载工作区 -> 启动 Lua 虚拟机 -> 释放内置脚本 -> 引导 -> 注册 MCP 工具
    void Initialize();
    bool ready() const { return ready_; }

    LuaEngine::Result Exec(const std::string& code, int timeout_ms = 20000);
    LuaEngine::Result Shell(const std::string& line, int timeout_ms = 20000);

    std::string SkillsJson();
    std::string ModsJson();
    LuaEngine::Result RunSkill(const std::string& name, const std::string& args_json);
    LuaEngine::Result ModAction(const std::string& action, const std::string& name = "");

    // 把内置脚本写到工作区（只在版本变化时覆盖，用户改过的文件不会被踩）
    void EnsureScripts();
    void RunSelftestOnce();

private:
    Agent() = default;
    void RegisterMcpTools();

    bool ready_ = false;
};
