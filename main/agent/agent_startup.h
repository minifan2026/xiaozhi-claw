// agent_startup.h —— 开机 STARTUP：C 写事实，Lua 决定流程
#pragma once

#include <string>

namespace agent {

// 组装 /data/sysinfo.txt 的内容（芯片、flash、psram、面板、内存、版本）
std::string BuildSysinfoText();

// 写 /data/sysinfo.txt 并执行 /sys/startup.lua（系统级，agent 不可读）
void StartupOnce();

}  // namespace agent
