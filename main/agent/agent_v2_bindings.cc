// agent_v2_bindings.cc — v2 "系统调用组"的 Lua 入口
//
// 只加三样东西，其余全在 /runtime 的 Lua 里：
//   sys.exec(path, ...)   按完整路径执行 Lua，stdout 进 Job 捕获缓冲，出错抛 Lua 错误
//   sys.eval(src, name)   直接执行源码字符串（调试/热试验）
//   rt.*                  分区/升级/回滚/播种（唯一需要 esp_ota_* 的地方）
//   net.download(url,path) 流式下载（镜像不能整包进 512KB 堆）
//   sys.millis()           ms 计时，给 ping/升级测速用
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>

#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_ota_ops.h"
#include "esp_system.h"

#include <dirent.h>
#include <sys/stat.h>

#include "agent_engine.h"   // 必须最先：补 LLONG_MAX 并引入 lua 头
#include "agent_cache.h"
#include "agent_runtime.h"
#include "agent_media.h"
#include "agent_ui.h"
#include "board.h"
#include "display.h"
#include "mcp_server.h"

extern "C" {
#include "mbedtls/base64.h"
}

namespace agent {

static const char* TAG = "agent_v2";

static int s_exec_depth = 0;
static constexpr int kExecMaxDepth = 8;

// ---------------------------------------------------------------- sys.exec

static int l_sys_exec(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    if (path[0] != '/' || strstr(path, "..") != nullptr) {
        return luaL_error(L, "exec: absolute path required (no '..')");
    }
    if (s_exec_depth >= kExecMaxDepth) {
        return luaL_error(L, "exec: nested too deep (%d)", kExecMaxDepth);
    }

    int nargs = lua_gettop(L) - 1;
    std::string err;
    int rc = cache::PushChunk(L, path, &err);
    if (rc != LUA_OK) {
        return luaL_error(L, "exec %s: %s", path, err.c_str());
    }
    // 把栈顶函数挪到参数前面： (fn, args...) 已就位
    lua_insert(L, 2);

    s_exec_depth++;
    int prc = lua_pcall(L, nargs, LUA_MULTRET, 0);
    s_exec_depth--;

    if (prc != LUA_OK) {
        const char* msg = lua_tostring(L, -1);
        std::string out = msg ? msg : "runtime error";
        lua_pop(L, 1);
        // 命令行里带 file:line: 才有用；traceback 只取首行，避免把整栈塞进 MCP 回复
        size_t nl = out.find('\n');
        if (nl != std::string::npos) out.resize(nl);
        return luaL_error(L, "exec %s: %s", path, out.c_str());
    }

    // pcall 之后栈底是原函数/参数，结果从 index 1 开始
    int nres = lua_gettop(L) - 1;
    lua_remove(L, 1);
    return nres < 0 ? 0 : nres;
}

static int l_sys_eval(lua_State* L) {
    size_t len = 0;
    const char* src = luaL_checklstring(L, 1, &len);
    const char* name = luaL_optstring(L, 2, "=(eval)");
    int base = lua_gettop(L);  // src(+name)，执行完要摘掉

    std::string err;
    int rc = cache::PushSource(L, name, src, len, &err);
    if (rc != LUA_OK) return luaL_error(L, "eval: %s", err.c_str());
    if (lua_pcall(L, 0, LUA_MULTRET, 0) != LUA_OK) {
        const char* msg = lua_tostring(L, -1);
        std::string out = msg ? msg : "runtime error";
        lua_pop(L, 1);
        return luaL_error(L, "eval: %s", out.c_str());
    }
    int nres = lua_gettop(L) - base;
    for (int i = 0; i < base; i++) lua_remove(L, 1);
    return nres < 0 ? 0 : nres;
}

static int l_sys_millis(lua_State* L) {
    lua_pushinteger(L, static_cast<lua_Integer>(esp_timer_get_time() / 1000));
    return 1;
}

// ---------------------------------------------------------------- sys.tools

static bool EndsWith(const char* s, const char* suffix) {
    size_t n = strlen(s), m = strlen(suffix);
    return n >= m && strcmp(s + n - m, suffix) == 0;
}

static int l_sys_tools(lua_State* L) {
    DIR* d = opendir(AGENT_DIR_TOOLS);
    lua_newtable(L);
    if (d == nullptr) return 1;
    int i = 0;
    struct dirent* e = nullptr;
    while ((e = readdir(d)) != nullptr) {
        if (e->d_name[0] == '.' || !EndsWith(e->d_name, ".lua")) continue;
        size_t n = strlen(e->d_name) - 4;
        lua_pushlstring(L, e->d_name, n);
        lua_rawseti(L, -2, ++i);
    }
    closedir(d);
    return 1;
}

static int l_sys_which(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    if (strchr(name, '/') != nullptr) {
        lua_pushnil(L);
        return 1;
    }
    std::string p = std::string(AGENT_DIR_TOOLS) + "/" + name + ".lua";
    struct stat st;
    if (stat(p.c_str(), &st) == 0) lua_pushstring(L, p.c_str());
    else lua_pushnil(L);
    return 1;
}

// ---------------------------------------------------------------- rt.*

static void PushSpace(lua_State* L, const char* base) {
    SpaceInfo si = Runtime::Get().Space(base);
    lua_newtable(L);
    lua_pushboolean(L, si.mounted);
    lua_setfield(L, -2, "mounted");
    lua_pushinteger(L, static_cast<lua_Integer>(si.total));
    lua_setfield(L, -2, "total");
    lua_pushinteger(L, static_cast<lua_Integer>(si.used));
    lua_setfield(L, -2, "used");
    lua_pushinteger(L, static_cast<lua_Integer>(si.free_bytes));
    lua_setfield(L, -2, "free");
}

static int l_rt_space(lua_State* L) {
    lua_newtable(L);
    PushSpace(L, AGENT_DIR_RUNTIME);
    lua_setfield(L, -2, "runtime");
    PushSpace(L, AGENT_DIR_SYS);
    lua_setfield(L, -2, "sys");
    PushSpace(L, AGENT_DIR_DATA);
    lua_setfield(L, -2, "data");
    return 1;
}

static int l_rt_info(lua_State* L) {
    std::string json = Runtime::Get().SummaryJson();
    lua_pushlstring(L, json.data(), json.size());
    return 1;
}

static int l_rt_pending(lua_State* L) {
    lua_pushboolean(L, Runtime::Get().PendingUpgrade());
    return 1;
}

static int l_rt_ota_apply(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    bool reboot = lua_toboolean(L, 2) != 0;
    std::string err;
    int written = Runtime::Get().OtaApply(path, reboot, &err);
    if (written < 0) {
        lua_pushnil(L);
        lua_pushlstring(L, err.data(), err.size());
        return 2;
    }
    lua_pushinteger(L, written);
    return 1;
}

static int l_rt_mark_valid(lua_State* L) {
    Runtime::Get().MarkAppValid();
    return 0;
}

static int l_rt_rollback(lua_State* L) {
    // 直接回滚重启，不返回；失败则抛错让 Lua 侧看到
    esp_err_t e = esp_ota_mark_app_invalid_rollback_and_reboot();
    return luaL_error(L, "rollback failed: %s", esp_err_to_name(e));
}

static int l_rt_reseed(lua_State* L) {
    bool force = lua_toboolean(L, 1) != 0;
    lua_pushboolean(L, Runtime::Get().SeedIfNeeded(force));
    return 1;
}

static int l_rt_cache_stats(lua_State* L) {
    cache::Stats s = cache::GetStats();
    lua_newtable(L);
    lua_pushinteger(L, s.hits);
    lua_setfield(L, -2, "hits");
    lua_pushinteger(L, s.misses);
    lua_setfield(L, -2, "misses");
    lua_pushinteger(L, s.stored);
    lua_setfield(L, -2, "stored");
    lua_pushinteger(L, s.skipped_no_space);
    lua_setfield(L, -2, "skipped_no_space");
    lua_pushinteger(L, s.bypass);
    lua_setfield(L, -2, "bypass");
    return 1;
}

static int l_rt_cache_purge(lua_State* L) {
    cache::Purge();
    return 0;
}

// ---------------------------------------------------------------- net.download
// 流式下载到文件：固件堆只有 512KB，3MB 镜像不能整包进 Lua 字符串
static int l_net_download(lua_State* L) {
    const char* url = luaL_checkstring(L, 1);
    const char* path = luaL_checkstring(L, 2);
    int timeout = static_cast<int>(luaL_optinteger(L, 3, 30000));
    if (path[0] != '/') return luaL_error(L, "download: absolute path required");

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = timeout;
    cfg.buffer_size = 4096;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) return luaL_error(L, "download: init failed");

    if (esp_http_client_open(client, 0) != ESP_OK) {
        esp_http_client_cleanup(client);
        return luaL_error(L, "download: connect failed (%s)", url);
    }
    int content_len = esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    if (status != 200 && status != 206) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return luaL_error(L, "download: http %d", status);
    }

    FILE* f = fopen(path, "wb");
    if (f == nullptr) {
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return luaL_error(L, "download: cannot open %s", path);
    }

    static constexpr int kBuf = 4096;
    char* buf = static_cast<char*>(malloc(kBuf));
    if (buf == nullptr) {
        fclose(f);
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return luaL_error(L, "download: no mem");
    }

    size_t total = 0;
    while (true) {
        int n = esp_http_client_read(client, buf, kBuf);
        if (n < 0) {
            free(buf);
            fclose(f);
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            return luaL_error(L, "download: read failed at %u", (unsigned)total);
        }
        if (n == 0) break;
        if (fwrite(buf, 1, n, f) != (size_t)n) {
            free(buf);
            fclose(f);
            esp_http_client_close(client);
            esp_http_client_cleanup(client);
            return luaL_error(L, "download: write failed at %u (分区满?)", (unsigned)total);
        }
        total += n;
    }
    free(buf);
    fclose(f);
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    lua_newtable(L);
    lua_pushinteger(L, static_cast<lua_Integer>(total));
    lua_setfield(L, -2, "size");
    lua_pushinteger(L, content_len);
    lua_setfield(L, -2, "content_length");
    lua_pushinteger(L, status);
    lua_setfield(L, -2, "status");
    return 1;
}

static const luaL_Reg kV2Net[] = {
    {"download", l_net_download},
    {nullptr, nullptr},
};

// 把 v2 入口并到已有 sys / rt 表（v1 的 sys 表保留，不覆盖已有字段）
// ---------------------------------------------------------------- 传输 / 升级接口
// PC 端（或任意 MCP 客户端、网页、串口）把一份 Lua / 配置 / 资源推进设备，
// 设备把它落到自己的运行时目录，立刻生效：tools 加完就是新命令，skills/mods 加完就能装。
//
// 分级是硬边界：
//   user   可写 —— /data/ /runtime/{user,tools,skills,mods,shell,cache}/
//   system 一律拒绝 —— /sys/（提示词、开机脚本）、/runtime/lib、/runtime/core、
//                     /runtime/display（屏幕适配）、/runtime/shell.lua 本体
// 想做"能动态改 UI / 换内核"这种高级操作，必须人手动来（物理烧写、串口、自建 recovery），
// 不给模型这个口子，否则一次生成就能把底座改崩。
static bool IsProtectedPath(const char* path);   // 定义在后面（rt.fs 段）

static const char* kUserWritable[] = {
    "/data/",          "/runtime/user/",  "/runtime/tools/",
    "/runtime/skills/", "/runtime/mods/", "/runtime/shell/",
    "/runtime/cache/",
};

static const char* kSystemPrefix[] = {
    "/sys/", "/runtime/lib/", "/runtime/core/",
    "/runtime/display/", "/runtime/shell.lua",
};

static bool IsUserWritable(const char* path) {
    if (path == nullptr) return false;
    for (const char* p : kUserWritable) {
        if (strncmp(path, p, strlen(p)) == 0) return true;
    }
    return false;
}

static bool IsSystemPath(const char* path) {
    if (path == nullptr) return false;
    for (const char* p : kSystemPrefix) {
        if (strncmp(path, p, strlen(p)) == 0) return true;
    }
    return false;
}

// 返回拒绝原因；nullptr 表示允许。MCP 与 Lua 两条路共用同一套判定。
static const char* DenyReason(const char* path) {
    if (IsProtectedPath(path)) return "受保护：只能人工改动";
    if (IsSystemPath(path)) {
        return "系统级：必须由人手动添加（烧写/串口/恢复模式），agent 只能写 /data 与 "
               "/runtime/{user,tools,skills,mods,shell,cache}";
    }
    if (!IsUserWritable(path)) return "不在可写白名单内（/data 与 /runtime/{user,tools,skills,mods,shell,cache}）";
    return nullptr;
}

static void CheckWritable(lua_State* L, const char* fn, const char* path) {
    const char* why = DenyReason(path);
    if (why != nullptr) luaL_error(L, "%s: %s %s", fn, path, why);
}

// sys.install(path, base64, append?) —— 外部推来的内容落盘
static int l_sys_install(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    size_t blen = 0;
    const char* b64 = luaL_checklstring(L, 2, &blen);
    bool append = lua_toboolean(L, 3) != 0;
    CheckWritable(L, "sys.install", path);

    // 允许 data:application/...;base64,xxx 这种前缀
    if (blen > 5 && strncmp(b64, "data:", 5) == 0) {
        const char* comma = static_cast<const char*>(memchr(b64, ',', blen));
        if (comma != nullptr) {
            blen -= static_cast<size_t>(comma + 1 - b64);
            b64 = comma + 1;
        }
    }

    size_t cap = blen * 3 / 4 + 8;
    std::vector<unsigned char> out(cap);
    size_t olen = 0;
    int rc = mbedtls_base64_decode(out.data(), out.size(), &olen,
                                   reinterpret_cast<const unsigned char*>(b64), blen);
    if (rc != 0) return luaL_error(L, "sys.install: base64 解码失败 (rc=%d)", rc);

    FILE* f = fopen(path, append ? "ab" : "wb");
    if (f == nullptr) return luaL_error(L, "sys.install: 打不开 %s", path);
    size_t w = fwrite(out.data(), 1, olen, f);
    fclose(f);
    if (w != olen) return luaL_error(L, "sys.install: 写入不完整 %s (%u/%u)", path,
                                     (unsigned)w, (unsigned)olen);
    lua_pushinteger(L, static_cast<lua_Integer>(w));
    return 1;
}

// sys.install_file(src, dst) —— 设备内搬运（例如 net.download 落到 /data/inbox 再装进来）
static int l_sys_install_file(lua_State* L) {
    const char* src = luaL_checkstring(L, 1);
    const char* dst = luaL_checkstring(L, 2);
    CheckWritable(L, "sys.install_file", dst);

    FILE* in = fopen(src, "rb");
    if (in == nullptr) return luaL_error(L, "sys.install_file: 打不开源文件 %s", src);
    FILE* out = fopen(dst, "wb");
    if (out == nullptr) {
        fclose(in);
        return luaL_error(L, "sys.install_file: 打不开目标 %s", dst);
    }
    char buf[512];
    size_t total = 0, n = 0;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            fclose(in);
            fclose(out);
            return luaL_error(L, "sys.install_file: 写入中断 %s", dst);
        }
        total += n;
    }
    fclose(in);
    fclose(out);
    lua_pushinteger(L, static_cast<lua_Integer>(total));
    return 1;
}

static const luaL_Reg kV2Sys[] = {
    {"exec", l_sys_exec},
    {"eval", l_sys_eval},
    {"tools", l_sys_tools},
    {"which", l_sys_which},
    {"millis", l_sys_millis},
    {"install", l_sys_install},
    {"install_file", l_sys_install_file},
    {nullptr, nullptr},
};

// ---------------------------------------------------------------- rt.fs（VFS 直读）
// /runtime /sys /data 是真 SPIFFS 挂载点，路径直接走 VFS，
// 不经过 v1 的 AgentFs（那是 /agent 虚拟根，留给技能/插件用）。
static bool IsProtectedPath(const char* p) {
    return p != nullptr && strstr(p, "/sys/prompt") != nullptr;
}

static int l_vfs_list(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    if (IsProtectedPath(path)) return luaL_error(L, "rt.fs.list: protected path");
    DIR* d = opendir(path);
    lua_newtable(L);
    if (d == nullptr) return 1;
    int i = 0;
    struct dirent* e = nullptr;
    while ((e = readdir(d)) != nullptr) {
        if (e->d_name[0] == '.') continue;
        std::string full = std::string(path) + "/" + e->d_name;
        if (IsProtectedPath(full.c_str())) continue;
        struct stat st = {};
        bool exists = stat(full.c_str(), &st) == 0;
        bool is_dir = exists && S_ISDIR(st.st_mode);
        lua_newtable(L);
        lua_pushstring(L, e->d_name);
        lua_setfield(L, -2, "name");
        lua_pushstring(L, is_dir ? "dir" : "file");
        lua_setfield(L, -2, "type");
        lua_pushinteger(L, is_dir ? 0 : static_cast<lua_Integer>(st.st_size));
        lua_setfield(L, -2, "size");
        lua_rawseti(L, -2, ++i);
    }
    closedir(d);
    return 1;
}

static int l_vfs_read(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    if (IsProtectedPath(path)) return luaL_error(L, "rt.fs.read: %s is protected", path);
    FILE* f = fopen(path, "rb");
    if (f == nullptr) return luaL_error(L, "rt.fs.read: %s: no such file", path);
    std::string data;
    char buf[512];
    while (true) {
        size_t n = fread(buf, 1, sizeof(buf), f);
        if (n == 0) break;
        data.append(buf, n);
    }
    fclose(f);
    lua_pushlstring(L, data.data(), data.size());
    return 1;
}

static int WriteCommon(lua_State* L, const char* mode, const char* who) {
    const char* path = luaL_checkstring(L, 1);
    size_t len = 0;
    const char* data = luaL_checklstring(L, 2, &len);
    if (IsProtectedPath(path)) return luaL_error(L, "%s: %s is protected", who, path);
    FILE* f = fopen(path, mode);
    if (f == nullptr) return luaL_error(L, "%s: %s: open failed", who, path);
    size_t n = fwrite(data, 1, len, f);
    fclose(f);
    lua_pushinteger(L, static_cast<lua_Integer>(n));
    return 1;
}

static int l_vfs_write(lua_State* L) { return WriteCommon(L, "wb", "rt.fs.write"); }
static int l_vfs_append(lua_State* L) { return WriteCommon(L, "ab", "rt.fs.append"); }

static int l_vfs_remove(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    if (IsProtectedPath(path)) return luaL_error(L, "rt.fs.remove: %s is protected", path);
    lua_pushboolean(L, remove(path) == 0);
    return 1;
}

static int l_vfs_mkdir(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    if (mkdir(path, 0777) == 0) {
        lua_pushboolean(L, true);
        return 1;
    }
    struct stat st = {};
    lua_pushboolean(L, stat(path, &st) == 0 && S_ISDIR(st.st_mode));
    return 1;
}

static int l_vfs_exists(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    if (IsProtectedPath(path)) {
        lua_pushboolean(L, false);
        return 1;
    }
    struct stat st = {};
    lua_pushboolean(L, stat(path, &st) == 0);
    return 1;
}

static int l_vfs_stat(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    if (IsProtectedPath(path)) return luaL_error(L, "rt.fs.stat: %s is protected", path);
    struct stat st = {};
    if (stat(path, &st) != 0) {
        lua_pushnil(L);
        return 1;
    }
    lua_newtable(L);
    lua_pushinteger(L, static_cast<lua_Integer>(st.st_size));
    lua_setfield(L, -2, "size");
    lua_pushstring(L, S_ISDIR(st.st_mode) ? "dir" : "file");
    lua_setfield(L, -2, "type");
    lua_pushinteger(L, static_cast<lua_Integer>(st.st_mtime));
    lua_setfield(L, -2, "mtime");
    return 1;
}

static int l_rt_prompt(lua_State* L) {
    std::string p = Runtime::Get().Prompt();
    lua_pushlstring(L, p.data(), p.size());
    return 1;
}

static int l_rt_boot_pending(lua_State* L) {
    lua_pushboolean(L, Runtime::Get().BootScriptPending());
    return 1;
}

// ---------------------------------------------------------------- ui.mount / disp.panel
// C 层只给事实，布局由 Lua（/runtime/display/adapter.lua）算：
//   ui.mount(layout)  → true | nil, err
//   ui.unmount()
//   ui.active()       → bool
//   disp.panel()      → { w, h, depth, color, rot, touch, name }
static AgentUI::MountRect ReadRect(lua_State* L, int idx) {
    AgentUI::MountRect r;
    if (!lua_istable(L, idx)) return r;
    int abs = lua_absindex(L, idx);
    const char* names[] = {"x", "y", "w", "h"};
    int* fields[] = {&r.x, &r.y, &r.w, &r.h};
    for (int i = 0; i < 4; i++) {
        lua_getfield(L, abs, names[i]);
        if (lua_isnumber(L, -1)) *fields[i] = static_cast<int>(lua_tointeger(L, -1));
        lua_pop(L, 1);
    }
    return r;
}

static void ReadLayout(lua_State* L, int idx, AgentUI::LayoutSpec* out) {
    int abs = lua_absindex(L, idx);

    lua_getfield(L, abs, "key");
    if (lua_isstring(L, -1)) out->key = lua_tostring(L, -1);
    lua_pop(L, 1);

    lua_getfield(L, abs, "status_h");
    if (lua_isnumber(L, -1)) out->status_h = static_cast<int>(lua_tointeger(L, -1));
    lua_pop(L, 1);

    lua_getfield(L, abs, "text");
    out->text = ReadRect(L, -1);
    if (lua_istable(L, -1)) {
        lua_getfield(L, -1, "lines");
        if (lua_isnumber(L, -1)) out->text_lines = static_cast<int>(lua_tointeger(L, -1));
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    if (out->text_lines == 0) out->text_lines = 2;

    lua_getfield(L, abs, "emote");
    out->emote = ReadRect(L, -1);
    lua_pop(L, 1);

    lua_getfield(L, abs, "buttons");
    if (lua_istable(L, -1)) {
        int btns = lua_absindex(L, -1);
        struct {
            const char* name;
            AgentUI::MountRect* rect;
            std::string* label;
            const char* fallback;
        } items[] = {
            {"inc", &out->btn_inc, &out->label_inc, "<"},
            {"confirm", &out->btn_confirm, &out->label_confirm, "OK"},
            {"dec", &out->btn_dec, &out->label_dec, ">"},
        };
        for (auto& item : items) {
            lua_getfield(L, btns, item.name);
            *item.rect = ReadRect(L, -1);
            if (lua_istable(L, -1)) {
                lua_getfield(L, -1, "label");
                if (lua_isstring(L, -1)) *item.label = lua_tostring(L, -1);
                lua_pop(L, 1);
            }
            lua_pop(L, 1);
            if (item.label->empty()) *item.label = item.fallback;
        }
    }
    lua_pop(L, 1);
}

static int l_ui_mount(lua_State* L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    AgentUI::LayoutSpec layout;
    ReadLayout(L, 1, &layout);
    if (!AgentUI::GetInstance().MountLayout(layout)) {
        lua_pushnil(L);
        lua_pushstring(L, "ui.mount: 界面不可用（没有 Display 或没编进 LVGL）");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_ui_unmount(lua_State* L) {
    AgentUI::GetInstance().UnmountLayout();
    return 0;
}

static int l_ui_active(lua_State* L) {
    lua_pushboolean(L, AgentUI::GetInstance().LayoutActive());
    return 1;
}

static int l_disp_panel(lua_State* L) {
    Display* display = Board::GetInstance().GetDisplay();
    if (display == nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "disp.panel: 这块板子没有 Display");
        return 2;
    }
    lua_newtable(L);
    lua_pushinteger(L, display->width());
    lua_setfield(L, -2, "w");
    lua_pushinteger(L, display->height());
    lua_setfield(L, -2, "h");
#ifdef LV_COLOR_DEPTH
    lua_pushinteger(L, LV_COLOR_DEPTH);
#else
    lua_pushinteger(L, 16);
#endif
    lua_setfield(L, -2, "depth");
    lua_pushstring(L, "rgb565");
    lua_setfield(L, -2, "color");
    lua_pushinteger(L, 0);
    lua_setfield(L, -2, "rot");
    lua_pushboolean(L, 0);
    lua_setfield(L, -2, "touch");
    lua_pushstring(L, Board::GetInstance().GetBoardType().c_str());
    lua_setfield(L, -2, "name");
    return 1;
}

static const luaL_Reg kV2Ui[] = {
    {"mount", l_ui_mount},
    {"unmount", l_ui_unmount},
    {"active", l_ui_active},
    {nullptr, nullptr},
};

static const luaL_Reg kV2Disp[] = {
    {"panel", l_disp_panel},
    {nullptr, nullptr},
};

static const luaL_Reg kV2Fs[] = {
    {"list", l_vfs_list},   {"read", l_vfs_read},   {"write", l_vfs_write},
    {"append", l_vfs_append}, {"remove", l_vfs_remove}, {"mkdir", l_vfs_mkdir},
    {"exists", l_vfs_exists}, {"stat", l_vfs_stat},   {nullptr, nullptr},
};
static const luaL_Reg kV2Rt[] = {
    {"space", l_rt_space},
    {"info", l_rt_info},
    {"pending", l_rt_pending},
    {"ota_apply", l_rt_ota_apply},
    {"mark_valid", l_rt_mark_valid},
    {"reseed", l_rt_reseed},
    {"rollback", l_rt_rollback},
    {"prompt", l_rt_prompt},
    {"boot_pending", l_rt_boot_pending},
    {"cache_stats", l_rt_cache_stats},
    {"cache_purge", l_rt_cache_purge},
    {nullptr, nullptr},
};

static void MergeTable(lua_State* L, const char* name, const luaL_Reg* regs) {
    lua_getglobal(L, name);
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setglobal(L, name);
    }
    for (const luaL_Reg* r = regs; r->name != nullptr; r++) {
        lua_pushcfunction(L, r->func);
        lua_setfield(L, -2, r->name);
    }
    lua_pop(L, 1);
}

int OpenV2(lua_State* L) {
    MergeTable(L, "sys", kV2Sys);
    MergeTable(L, "rt", kV2Rt);
    MergeTable(L, "ui", kV2Ui);      // ui.mount / ui.unmount / ui.active
    MergeTable(L, "disp", kV2Disp);  // disp.panel()
    RegisterMediaBindings(L);        // audio.tone/play/volume/info + ui.blit
    // rt.fs 子表：VFS 直读 /runtime /sys /data
    lua_getglobal(L, "rt");
    luaL_newlib(L, kV2Fs);
    lua_setfield(L, -2, "fs");
    lua_pop(L, 1);
    MergeTable(L, "net", kV2Net);
    ESP_LOGI(TAG, "v2 syscall group ready (exec/eval/tools/which + rt.*)");
    return 0;
}

}  // namespace agent

// ---------------------------------------------------------------- 对外 MCP 工具
// 三个都是"拉式"接口：设备没有推送能力，agent 必须主动调一次才拿得到东西。
void RegisterV2McpTools() {
    auto& server = McpServer::GetInstance();

    server.AddTool(
        "self.sys.boot",
        "取回开机自启命令（/sys/boot.lsh）的执行结果。设备没有推送通道，开机命令只会标记 pending，"
        "必须由你主动调用一次才会执行并把结果回写，调用后即 ack（生成 /sys/boot.done）。"
        "每次被唤醒后应当先调一次。",
        PropertyList(),
        [](const PropertyList&) -> ToolResult {
            auto r = LuaEngine::GetInstance().CallGlobal("agent_sys_boot");
            if (!r.ok) {
                return std::unexpected(r.error);
            }
            return r.output.empty() ? std::string("(no boot script)") : r.output;
        });

    server.AddTool(
        "self.sys.prompt",
        "取回设备注入的系统提示词（/sys/prompt.lua 的渲染结果）。内容包含设备角色、可用能力、开机回写约定。",
        PropertyList(),
        [](const PropertyList&) -> ToolResult {
            auto text = agent::Runtime::Get().Prompt();
            return text.empty() ? std::string("(no prompt)") : text;
        });

    server.AddTool(
        "self.sys.mem",
        "本地环回记忆：写入或读取设备上的长期便签（/data/mem/notes.jsonl）。"
        "action=add 需要 text；action=tail 可选 n（默认 10）；action=clear 清空。"
        "重要结论写进来，下次开机 tail 取回，实现跨会话记忆。",
        PropertyList(std::vector<Property>{Property("action", kPropertyTypeString),
                      Property("text", kPropertyTypeString, ""),
                      Property("n", kPropertyTypeInteger, 10)}),
        [](const PropertyList& properties) -> ToolResult {
            auto action = properties["action"].value<std::string>();
            auto text = properties["text"].value<std::string>();
            auto n = properties["n"].value<int>();
            LuaEngine::Result r;
            if (action == "add") {
                if (text.empty()) {
                    return std::unexpected(std::string("text is required for action=add"));
                }
                r = LuaEngine::GetInstance().CallGlobal("__agent_mem_note", text);
            } else if (action == "clear") {
                r = LuaEngine::GetInstance().CallGlobal("__agent_mem_clear");
            } else {
                r = LuaEngine::GetInstance().CallGlobal("__agent_mem_tail",
                                                        std::to_string(n));
            }
            if (!r.ok) {
                return std::unexpected(r.error);
            }
            return r.output;
        });

    // 传输 / 升级接口：PC 端（或任意 MCP 客户端）把一份 Lua / 配置 / 资源推进设备
    server.AddTool(
        "self.sys.push",
        "把内容推进设备运行时，落盘即生效（tools 加完就是新命令，skills/mods/.lsh 同理）。"
        "可写范围只有 user 级：/data、/runtime/{user,tools,skills,mods,shell,cache}。"
        "系统级目标（/sys 提示词与开机脚本、/runtime/lib、/runtime/core、/runtime/display 屏幕适配、"
        "/runtime/shell.lua 本体）一律拒绝——那些能改 UI、能换内核的高级操作必须由人手动加，"
        "只能靠烧写 / 串口 / 恢复模式，不走这个口子。"
        "大文件用 append=true 分块续写。",
        PropertyList(std::vector<Property>{
            Property("path", kPropertyTypeString),
            Property("content", kPropertyTypeString),
            Property("mode", kPropertyTypeString, "overwrite"),
            Property("tier", kPropertyTypeString, "user")}),
        [](const PropertyList& properties) -> ToolResult {
            auto path = properties["path"].value<std::string>();
            auto content = properties["content"].value<std::string>();
            auto mode = properties["mode"].value<std::string>();
            auto tier = properties["tier"].value<std::string>();

            if (tier != "user") {
                return std::unexpected(std::string(
                    "拒绝：tier=") + tier +
                    "。系统级改动（提示词 / 内核 Lua / 屏幕适配 / 开机脚本）必须由人手动完成，"
                    "agent 只能写 user 级路径。");
            }
            const char* why = agent::DenyReason(path.c_str());
            if (why != nullptr) {
                return std::unexpected(path + " " + why);
            }

            size_t blen = content.size();
            const char* b64 = content.c_str();
            if (blen > 5 && strncmp(b64, "data:", 5) == 0) {
                const char* comma = static_cast<const char*>(memchr(b64, ',', blen));
                if (comma != nullptr) {
                    blen -= static_cast<size_t>(comma + 1 - b64);
                    b64 = comma + 1;
                }
            }
            std::vector<unsigned char> out(blen * 3 / 4 + 8);
            size_t olen = 0;
            int rc = mbedtls_base64_decode(out.data(), out.size(), &olen,
                                           reinterpret_cast<const unsigned char*>(b64), blen);
            if (rc != 0) {
                return std::unexpected(std::string("base64 解码失败 (rc=") + std::to_string(rc) + ")");
            }
            bool append = (mode == "append");
            FILE* f = fopen(path.c_str(), append ? "ab" : "wb");
            if (f == nullptr) {
                return std::unexpected("打不开 " + path);
            }
            size_t w = fwrite(out.data(), 1, olen, f);
            fclose(f);
            if (w != olen) {
                return std::unexpected("写入不完整 " + path);
            }
            return std::string("installed ") + path + " (" + std::to_string(w) + " bytes)";
        });
}