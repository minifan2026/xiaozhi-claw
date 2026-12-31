#pragma once

// 内置脚本（由 tools/embed_scripts.py 从 main/agent/scripts/ 生成）
// 首次启动或版本变化时写入工作区，之后以工作区中的文件为准，支持热更新。

extern const char kAgentCoreLua[];
extern const char kAgentShellLua[];
extern const char kMcpRemoteLua[];
extern const char kSkillSysmonLua[];
extern const char kModConsoleLua[];
