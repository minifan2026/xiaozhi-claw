// agent_node.h —— 设备互联（节点模式）
//
// 目标：任一小智设备都能被"另一个小智"或 PC 远程调度引脚，
// 小白只要插上电、连上同一个 WiFi，就能让会说话的那台去控裸板。
//
// 协议刻意做成一行文本、UDP：
//   发现：广播 "XZD"              → 应答 "XZN <name> <port> <chip>"
//   命令："XZ1 <token> <op> ..."  → 应答 "OK ..." / "ERR ..."
//   op:  i                 取设备信息
//        m <pin> <mode>     mode: out/out_od/in/in_pullup/in_pulldown
//        w <pin> <0|1>      写电平（自动切输出）
//        r <pin>            读电平
//        t <pin>            翻转
//        p <pin> <us>       脉冲
//        a <ch>             ADC 原始值（0-9 ADC1，10-19 ADC2）
//   token 取自 /data/node.key（没有就用默认 "xiaozhi"）
//
// 不做 HTTP、不占 Lua 锁：所有命令在独立任务里直接操作 GPIO，
// 这样即使 agent 正在跑脚本，控引脚也不会被阻塞。
#pragma once

#include <string>

namespace agent {

class AgentNode {
public:
    // 读 /data/node.conf：第一行 on/off，第二行端口（可选），第三行 key（可选）
    // 默认 off —— 主设备（带屏会说话的那台）不主动当节点，裸板才开。
    static void StartIfEnabled();
    static void Start(int port, const std::string& key);
    static void Stop();
    static bool running();
    static int port();
    static std::string name();

private:
    static void* TaskEntry(void* arg);
};

}  // namespace agent
