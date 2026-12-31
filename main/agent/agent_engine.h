// agent_engine.h —— 单实例 Lua 虚拟机与执行队列
//
// 设计要点：
// 1. 一个进程内只有一个 lua_State，跑在独立的 FreeRTOS 任务上，串行执行，
//    所以 Lua 侧永远不需要考虑并发。
// 2. 所有执行都走 lua_pcall，错误与堆栈完整回传，绝不让异常逃出。
// 3. 内存上限 + 指令计数超时：脚本写坏了只会拿到报错，不会拖死设备。
// 4. 对外只有 Exec / CallGlobal 两个入口，C 绑定、skill、mod 全建在它之上。

#pragma once

#include <atomic>
#include <cstdint>
#include <string>

// ESP-IDF 的 newlib 在 C++ 模式下 __ISO_C_VISIBLE < 1999，<limits.h> 不会给出
// LLONG_MAX，而 luaconf.h 用它判断整数类型。这里补上（与 newlib 的取值一致）。
#include <limits.h>
#ifndef LLONG_MAX
#define LLONG_MAX __LONG_LONG_MAX__
#define LLONG_MIN (-LLONG_MAX - 1LL)
#define ULLONG_MAX (LLONG_MAX * 2ULL + 1ULL)
#endif

extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

class LuaEngine {
public:
    struct Result {
        bool ok = false;
        std::string output;  // 成功时的返回值/输出
        std::string error;   // 失败时的错误信息（含 traceback）
    };

    static LuaEngine& GetInstance();

    // 建立虚拟机、注册绑定、执行引导脚本。必须在主任务里调用一次。
    bool Start();

    // 执行一段 Lua 源码。chunkname 只用于报错定位。
    Result Exec(const std::string& code, const std::string& chunkname = "=<exec>",
                int timeout_ms = 15000);

    // 执行工作区里的一个 .lua 文件（相对路径，如 "/skills/foo.skill.lua"）。
    Result ExecFile(const std::string& virtual_path, int timeout_ms = 15000);

    // 调用全局函数 fn(arg)，arg 为字符串；函数返回的字符串作为 output。
    Result CallGlobal(const char* fn, const std::string& arg = "", int timeout_ms = 15000);

    // 注册一个周期回调（例如 mod 的画面刷新），由 Lua 任务自己驱动，
    // 不需要额外的 esp_timer，也不会和作业队列抢锁。
    void SetTick(const char* fn, int interval_ms);

    bool started() const { return started_; }
    size_t memory_used() const { return memory_used_.load(); }
    lua_State* state() { return L_; }

    // 当前线程是否就是 Lua 任务。C 回调（例如动态 MCP 工具）靠它判断
    // 会不会自己调自己：在 Lua 任务里再排队等 Lua 任务，必然死锁。
    bool IsOnLuaTask() const { return task_ != nullptr && xTaskGetCurrentTaskHandle() == task_; }

    // 供 C 绑定使用：print / 日志输出会被捕获成当前作业的返回值
    void AppendCapture(const std::string& text) { capture_ += text; }
    void ClearCapture() { capture_.clear(); }

private:
    LuaEngine() = default;

    struct Job {
        enum class Kind { kExec, kCall, kQuit } kind = Kind::kExec;
        std::string code;
        std::string name;
        std::string arg;
        const char* fn = nullptr;
        int timeout_ms = 15000;
        Result result;
        SemaphoreHandle_t done = nullptr;
    };

    static void TaskEntry(void* arg);
    void Loop();
    void RunJob(Job* job);
    void SetupHook(int timeout_ms);
    static void Hook(lua_State* L, lua_Debug* ar);
    static void* Alloc(void* ud, void* ptr, size_t osize, size_t nsize);

    bool PushBootScripts();
    void InstallBindings();

    lua_State* L_ = nullptr;
    TaskHandle_t task_ = nullptr;
    QueueHandle_t queue_ = nullptr;
    bool started_ = false;
    std::atomic<size_t> memory_used_{0};
    size_t memory_limit_ = 0;
    int64_t deadline_us_ = 0;
    std::string capture_;  // 当前作业的 print 捕获缓冲
    std::string tick_fn_;  // 周期回调函数名
    int tick_interval_ms_ = 0;
    int64_t last_tick_us_ = 0;

    friend class AgentBindings;
};
