#pragma once

#include <cstddef>

// 内置脚本（由 tools/embed_scripts.py 从 main/agent/scripts/ 生成）
// 首次启动或版本变化时写入工作区，之后以工作区中的文件为准，支持热更新。

extern const char kAgentCoreLua[];
extern const char kAgentShellLua[];
extern const char kMcpRemoteLua[];
extern const char kSkillSysmonLua[];
extern const char kModConsoleLua[];

// v2 运行时（播种到 /runtime 分区）
extern const char kRuntimeShellLua[];
extern const size_t kRuntimeShellLuaLen;
extern const char kDisplayAdapterLua[];
extern const size_t kDisplayAdapterLuaLen;
extern const char kToolPingLua[];
extern const size_t kToolPingLuaLen;
extern const char kToolLsLua[];
extern const size_t kToolLsLuaLen;
extern const char kToolCatLua[];
extern const size_t kToolCatLuaLen;
extern const char kToolUpgradeLua[];
extern const size_t kToolUpgradeLuaLen;
extern const char kToolDispLua[];
extern const size_t kToolDispLuaLen;
extern const char kToolSndLua[];
extern const size_t kToolSndLuaLen;
extern const char kToolImgLua[];
extern const size_t kToolImgLuaLen;
extern const char kToolSelftestLua[];
extern const size_t kToolSelftestLuaLen;
extern const char kToolGpioLua[];
extern const size_t kToolGpioLuaLen;
extern const char kToolLibsLua[];
extern const size_t kToolLibsLuaLen;
extern const char kToolPcmcpLua[];
extern const size_t kToolPcmcpLuaLen;
extern const char kLibSha256Lua[];
extern const size_t kLibSha256LuaLen;
extern const char kLibPcmcpLua[];
extern const size_t kLibPcmcpLuaLen;
extern const char kToolInstallLua[];
extern const size_t kToolInstallLuaLen;
extern const char kToolMemLua[];
extern const size_t kToolMemLuaLen;
extern const char kSysStartupLua[];
extern const size_t kSysStartupLuaLen;
extern const char kSysPromptLua[];
extern const size_t kSysPromptLuaLen;
extern const size_t kMcpRemoteLuaLen;
