#include "agent_engine.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <cstring>
#include <string>

#include "agent/agent_fs.h"
#include "sdkconfig.h"

// 原生 Lua 扩展的注册函数（LPeg 在 agent/lpeg/lptree.c，zlib 绑定在 agent/lua_zlib.c）
extern "C" int luaopen_lpeg(lua_State* L);
extern "C" int luaopen_zlib(lua_State* L);

static const char* TAG = "AgentLua";

#ifndef CONFIG_AGENT_LUA_MEM_LIMIT_KB
#define CONFIG_AGENT_LUA_MEM_LIMIT_KB 512
#endif
#ifndef CONFIG_AGENT_TASK_STACK_KB
#define CONFIG_AGENT_TASK_STACK_KB 24
#endif
#ifndef CONFIG_AGENT_TASK_PRIORITY
#define CONFIG_AGENT_TASK_PRIORITY 5
#endif

// 每个 hook 周期检查一次超时；周期越小响应越快，开销也越大。
static constexpr int kHookCount = 2000;

LuaEngine& LuaEngine::GetInstance() {
    static LuaEngine instance;
    return instance;
}

void* LuaEngine::Alloc(void* ud, void* ptr, size_t osize, size_t nsize) {
    auto* self = static_cast<LuaEngine*>(ud);
    if (nsize == 0) {
        if (ptr != nullptr) {
            heap_caps_free(ptr);
            self->memory_used_ -= osize;
        }
        return nullptr;
    }

    size_t used = self->memory_used_.load();
    size_t base = ptr == nullptr ? 0 : osize;
    size_t next = used - base + nsize;
    if (next > self->memory_limit_) {
        ESP_LOGE(TAG, "lua heap limit reached: need %u more, used %u/%u", (unsigned)nsize,
                 (unsigned)used, (unsigned)self->memory_limit_);
        return nullptr;
    }

    void* p = nullptr;
#if CONFIG_SPIRAM
    p = heap_caps_realloc(ptr, nsize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#endif
    if (p == nullptr) {
        p = heap_caps_realloc(ptr, nsize, MALLOC_CAP_8BIT);
    }
    if (p == nullptr) {
        return nullptr;
    }
    self->memory_used_ = next;
    return p;
}

void LuaEngine::Hook(lua_State* L, lua_Debug* ar) {
    (void)ar;
    // lua_getextraspace 里存的是引擎指针（见 Start()）
    auto* engine = *static_cast<LuaEngine**>(lua_getextraspace(L));
    if (engine != nullptr && engine->deadline_us_ > 0 &&
        esp_timer_get_time() > engine->deadline_us_) {
        engine->deadline_us_ = 0;
        luaL_error(L, "script exceeded its time budget");
    }
}

void LuaEngine::SetupHook(int timeout_ms) {
    deadline_us_ = esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000;
    lua_sethook(L_, &LuaEngine::Hook, LUA_MASKCOUNT, kHookCount);
}

// 标准库落地配置：openlibs 已经把 base/coroutine/string/table/math/io/os/utf8/
// package/debug 全开，但脚本路径和"设备上没有 /bin/sh"这两件事要在这里对齐，
// 免得 Lua 侧一 require 就找不到文件、一 popen 就崩。
static const char kStdlibSetup[] = R"LUA(
package.path = "/runtime/lib/?.lua;/runtime/lib/?/init.lua;/runtime/mod/?.lua;/data/lib/?.lua;/data/?.lua;./?.lua"
package.cpath = ""
local function no_shell()
  return nil, "no /bin/sh on device: use shell tools (.lsh) instead"
end
if os then
  os.execute = no_shell
  os.exit = function() return no_shell() end
  os.getenv = os.getenv or function() return nil end
end
if io then
  io.popen = no_shell
  io.tmpfile = io.tmpfile or function() return nil, "tmpfile unsupported" end
end
-- 设备上可用的标准库清单，给 shell/selftest 查
local function has(name)
  local ok, lib = pcall(require, name)
  if not ok then return false end
  return lib ~= nil
end
_G.__libs = {
  "base", "coroutine", "string", "table", "math", "io", "os", "utf8", "package", "debug",
  -- 原生（C 侧）扩展
  "lpeg", "zlib", "json",
  -- 纯 Lua 移植层
  "dkjson", "lfs", "struct", "socket", "ssl", "re"
}
_G.__libs_ready = {}
-- 纯 Lua 层要等 /runtime 挂上才找得到，所以探活做成函数，谁需要谁调
-- （startup.lua 的 libs_report 会调一次；shell 的 libs 工具也会调）
function _G.__libs_probe()
  local ready = {}
  for _, n in ipairs(_G.__libs) do
    ready[n] = (n == "base") or has(n)
  end
  _G.__libs_ready = ready
  return ready
end
__libs_probe()
)LUA";

bool LuaEngine::Start() {
    if (started_) {
        return true;
    }

    memory_limit_ = static_cast<size_t>(CONFIG_AGENT_LUA_MEM_LIMIT_KB) * 1024;
    L_ = lua_newstate(&LuaEngine::Alloc, this);
    if (L_ == nullptr) {
        ESP_LOGE(TAG, "lua_newstate failed");
        return false;
    }
    // lua_getextraspace 里放引擎指针，hook 靠它拿到 deadline。
    *static_cast<LuaEngine**>(lua_getextraspace(L_)) = this;

    luaL_openlibs(L_);
    // 原生扩展：LPeg（模式匹配）与 zlib（压缩/CRC）。都是"注册即用"，脚本 require 直接拿到。
    luaL_requiref(L_, "lpeg", luaopen_lpeg, 1);
    lua_pop(L_, 1);
    luaL_requiref(L_, "zlib", luaopen_zlib, 1);
    lua_pop(L_, 1);
    if (luaL_dostring(L_, kStdlibSetup) != LUA_OK) {
        const char* err = lua_tostring(L_, -1);
        ESP_LOGW(TAG, "stdlib setup failed: %s", err != nullptr ? err : "?");
        lua_pop(L_, 1);
    } else {
        lua_getglobal(L_, "__libs_ready");
        std::string ready;
        if (lua_istable(L_, -1)) {
            lua_pushnil(L_);
            while (lua_next(L_, -2) != 0) {
                if (lua_isboolean(L_, -1) && lua_toboolean(L_, -1)) {
                    if (!ready.empty()) ready += ",";
                    ready += lua_tostring(L_, -2);
                }
                lua_pop(L_, 1);
            }
        }
        lua_pop(L_, 1);
        ESP_LOGI(TAG, "stdlib ok: %s", ready.c_str());
    }
    InstallBindings();

    queue_ = xQueueCreate(8, sizeof(Job*));
    if (queue_ == nullptr) {
        ESP_LOGE(TAG, "failed to create exec queue");
        return false;
    }
    BaseType_t ok = xTaskCreate(&LuaEngine::TaskEntry, "agent_lua",
                                CONFIG_AGENT_TASK_STACK_KB * 1024, this,
                                CONFIG_AGENT_TASK_PRIORITY, &task_);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create lua task");
        return false;
    }
    started_ = true;
    ESP_LOGI(TAG, "lua %s ready, heap used %u bytes", LUA_VERSION_NUM >= 504 ? "5.4" : "5.x",
             (unsigned)memory_used_.load());
    return true;
}

void LuaEngine::TaskEntry(void* arg) {
    static_cast<LuaEngine*>(arg)->Loop();
}

void LuaEngine::Loop() {
    while (true) {
        Job* job = nullptr;
        // 有空作业就处理，没有就看周期回调是否到期；20ms 一轮，够省电也够流畅。
        if (xQueueReceive(queue_, &job, pdMS_TO_TICKS(20)) == pdTRUE && job != nullptr) {
            if (job->kind == Job::Kind::kQuit) {
                break;
            }
            RunJob(job);
            if (job->done != nullptr) {
                xSemaphoreGive(job->done);
            }
            continue;
        }
        if (tick_interval_ms_ > 0 && !tick_fn_.empty()) {
            int64_t now = esp_timer_get_time();
            if (now - last_tick_us_ >= static_cast<int64_t>(tick_interval_ms_) * 1000) {
                last_tick_us_ = now;
                Job tick_job;
                tick_job.kind = Job::Kind::kCall;
                tick_job.fn = tick_fn_.c_str();
                tick_job.timeout_ms = 2000;
                tick_job.done = nullptr;
                RunJob(&tick_job);
            }
        }
    }
    vTaskDelete(nullptr);
}

void LuaEngine::SetTick(const char* fn, int interval_ms) {
    tick_fn_ = fn != nullptr ? fn : "";
    tick_interval_ms_ = interval_ms;
    last_tick_us_ = esp_timer_get_time();
}

void LuaEngine::RunJob(Job* job) {
    capture_.clear();
    SetupHook(job->timeout_ms);

    int base = lua_gettop(L_);
    int rc = LUA_OK;

    if (job->kind == Job::Kind::kExec) {
        rc = luaL_loadbufferx(L_, job->code.data(), job->code.size(), job->name.c_str(), "t");
        if (rc == LUA_OK) {
            rc = lua_pcall(L_, 0, 1, 0);
        }
    } else {
        lua_getglobal(L_, job->fn);
        if (!lua_isfunction(L_, -1)) {
            lua_settop(L_, base);
            job->result.ok = false;
            job->result.error = std::string("function not found: ") + job->fn;
            deadline_us_ = 0;
            lua_sethook(L_, nullptr, 0, 0);
            return;
        }
        lua_pushlstring(L_, job->arg.data(), job->arg.size());
        rc = lua_pcall(L_, 1, 1, 0);
    }

    deadline_us_ = 0;
    lua_sethook(L_, nullptr, 0, 0);

    if (rc != LUA_OK) {
        const char* msg = lua_tostring(L_, -1);
        job->result.ok = false;
        job->result.error = msg != nullptr ? msg : "unknown lua error";
        lua_settop(L_, base);
        return;
    }

    job->result.ok = true;
    if (lua_gettop(L_) > base) {
        if (lua_isstring(L_, -1)) {
            size_t len = 0;
            const char* s = lua_tolstring(L_, -1, &len);
            job->result.output = std::string(s, len);
        }
        lua_settop(L_, base);
    }
    if (job->result.output.empty()) {
        job->result.output = capture_;
    }
}

LuaEngine::Result LuaEngine::Exec(const std::string& code, const std::string& chunkname,
                                  int timeout_ms) {
    if (!started_) {
        return {false, "", "lua engine not started"};
    }
    Job* job = new Job();
    job->kind = Job::Kind::kExec;
    job->code = code;
    job->name = chunkname;
    job->timeout_ms = timeout_ms;
    job->done = xSemaphoreCreateBinary();

    if (xQueueSend(queue_, &job, pdMS_TO_TICKS(3000)) != pdTRUE) {
        vSemaphoreDelete(job->done);
        delete job;
        return {false, "", "agent is busy"};
    }
    // Lua 侧的超时由 hook 兜底；这里的等待上限只为防御 C 绑定里的阻塞调用。
    if (xSemaphoreTake(job->done, pdMS_TO_TICKS(timeout_ms + 30000)) != pdTRUE) {
        // 任务卡在 C 调用里：放弃等待，作业对象留给执行线程，绝不释放。
        return {false, "", "execution stalled (native call blocked)"};
    }
    Result r = job->result;
    vSemaphoreDelete(job->done);
    delete job;
    return r;
}

LuaEngine::Result LuaEngine::CallGlobal(const char* fn, const std::string& arg, int timeout_ms) {
    if (!started_) {
        return {false, "", "lua engine not started"};
    }
    Job* job = new Job();
    job->kind = Job::Kind::kCall;
    job->fn = fn;
    job->arg = arg;
    job->timeout_ms = timeout_ms;
    job->done = xSemaphoreCreateBinary();

    if (xQueueSend(queue_, &job, pdMS_TO_TICKS(3000)) != pdTRUE) {
        vSemaphoreDelete(job->done);
        delete job;
        return {false, "", "agent is busy"};
    }
    if (xSemaphoreTake(job->done, pdMS_TO_TICKS(timeout_ms + 30000)) != pdTRUE) {
        return {false, "", "execution stalled (native call blocked)"};
    }
    Result r = job->result;
    vSemaphoreDelete(job->done);
    delete job;
    return r;
}

LuaEngine::Result LuaEngine::ExecFile(const std::string& virtual_path, int timeout_ms) {
    std::string code;
    if (!AgentFs::GetInstance().ReadFile(virtual_path, &code)) {
        return {false, "", "file not found: " + virtual_path};
    }
    return Exec(code, "@" + virtual_path, timeout_ms);
}
