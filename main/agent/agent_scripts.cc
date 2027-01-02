// 本文件由 tools/embed_scripts.py 自动生成，请勿手工修改。
// 源文件在 main/agent/scripts/ 下。

#include "agent_scripts.h"

const char kAgentCoreLua[] = R"LUA(-- agent_core.lua —— 设备侧 Agent 运行时（可热更新）
--
-- 这一层是"系统内核"：负责组件（skill / mod）的发现、装载、卸载，
-- 以及给上层 shell 提供基础设施。它自己也是 Lua，所以整机行为可以在
-- 不重新编译固件的前提下被替换。
--
-- 设备上可用的全局能力（由固件注入）：
--   sys / fs / ui / gpio / net / mcp / json / agent.exec
--
-- 约定：
--   /skills/<名字>.skill.lua   技能，装载后挂在 self.skill[名字]
--   /mods/<名字>.mod.lua       插件，装载后挂在 self.mod[名字]
--   /lib/*.lua                 公共库，用 require_lib("xxx") 载入

local M = { version = "0.2.0" }

self = self or {}
self.skill = self.skill or {}
self.mod = self.mod or {}
self.active_mod = nil

-- ---------------- 路径 ----------------

function M.basename(path)
    return (path:gsub("/+$", ""):match("([^/]+)$")) or path
end

function M.dirname(path)
    return (path:gsub("/+$", ""):match("(.+)/[^/]+$")) or "/"
end

function M.stem(filename, suffix)
    if suffix and #filename >= #suffix + 1 and filename:sub(-#suffix) == suffix then
        return filename:sub(1, #filename - #suffix)
    end
    return (filename:gsub("%.[^.]*$", ""))
end

-- ---------------- 载入 ----------------

-- 从工作区载入一个 Lua 文件（返回它的返回值）
function M.loadfile(path)
    local src, err = fs.read(path)
    if not src then
        return nil, "cannot read " .. path
    end
    local chunk, loaderr = load(src, "@" .. path)
    if not chunk then
        return nil, loaderr
    end
    local ok, result = pcall(chunk)
    if not ok then
        return nil, tostring(result)
    end
    return result
end

-- 公用库：/lib/<名字>.lua，带缓存
local lib_cache = {}

function require_lib(name)
    if lib_cache[name] ~= nil then
        return lib_cache[name]
    end
    local path = "/lib/" .. name .. ".lua"
    local value, err = M.loadfile(path)
    if value == nil then
        error("require_lib failed: " .. name .. " (" .. tostring(err) .. ")")
    end
    lib_cache[name] = value
    return value
end

-- ---------------- 动态 MCP 工具 ----------------
--
-- 设备本身是 MCP server，工具表在固件里是静态的。这一层让 Lua 在运行时
-- 往那张表里加工具（mcp.register / mcp.unregister），于是“给设备加一个新
-- 技能”变成了写一个 Lua 文件 + 热加载，而不是重新 OTA 一版固件。
--
-- 调用方向：模型 -> MCP server(C++) -> 这里(C++) -> __agent_dyn_mcp_invoke
--          -> 注册时给的 handler(args) -> 返回值当文本结果。
-- handler 必须返回字符串，或返回 table（会转成 JSON 文本）。

local dyn = {}
M.dyn_mcp = dyn

function M.register_mcp(name, spec)
    if type(name) ~= "string" or name == "" then
        return nil, "mcp name required"
    end
    if type(spec) ~= "table" or type(spec.handler) ~= "function" then
        return nil, "spec.handler must be a function"
    end
    if dyn[name] ~= nil then
        mcp.unregister(name)
    end
    dyn[name] = { handler = spec.handler, description = spec.description or "" }
    local ok, err = pcall(mcp.register, name, spec)
    if not ok then
        dyn[name] = nil
        return nil, tostring(err)
    end
    return true
end

function M.unregister_mcp(name)
    dyn[name] = nil
    pcall(mcp.unregister, name)
    return true
end

-- C 侧调用的桥：payload = "工具名\n参数JSON"
function __agent_dyn_mcp_invoke(payload)
    payload = tostring(payload or "")
    local cut = payload:find("\n", 1, true)
    local name, args_json
    if cut then
        name = payload:sub(1, cut - 1)
        args_json = payload:sub(cut + 1)
    else
        name = payload
        args_json = "{}"
    end
    local entry = dyn[name]
    if not entry then
        return "error: dynamic tool not registered: " .. name
    end
    local args = {}
    if args_json and args_json ~= "" then
        local ok, parsed = pcall(json.decode, args_json)
        if ok and type(parsed) == "table" then
            args = parsed
        end
    end
    local ok, result = pcall(entry.handler, args)
    if not ok then
        return "error: " .. tostring(result)
    end
    if result == nil then
        return "ok"
    end
    if type(result) == "table" then
        local encoded, err = pcall(json.encode, result)
        return encoded and tostring(encoded) or tostring(err)
    end
    return tostring(result)
end

-- ---------------- skill ----------------

function M.load_skill(name)
    local path = "/skills/" .. name .. ".skill.lua"
    local skill, err = M.loadfile(path)
    if type(skill) ~= "table" then
        return nil, err or (path .. " 必须 return 一个 table")
    end
    skill.name = skill.name or name
    skill.path = path
    if type(skill.init) == "function" then
        local ok, init_err = pcall(skill.init, skill)
        if not ok then
            return nil, "init failed: " .. tostring(init_err)
        end
    end
    self.skill[skill.name] = skill
    return skill
end

function M.unload_skill(name)
    local skill = self.skill[name]
    if not skill then
        return false
    end
    if type(skill.deinit) == "function" then
        pcall(skill.deinit, skill)
    end
    self.skill[name] = nil
    return true
end

function M.scan_skills()
    self.skill = {}
    local names = {}
    for _, file in ipairs(fs.list("/skills")) do
        if #file > 10 and file:sub(-10) == ".skill.lua" then
            local name = M.stem(file, ".skill.lua")
            local _, err = M.load_skill(name)
            if err then
                sys.log("skill load failed: " .. name .. " -> " .. tostring(err), "e")
            else
                names[#names + 1] = name
            end
        end
    end
    return names
end

-- ---------------- mod ----------------

function M.load_mod(name)
    local path = "/mods/" .. name .. ".mod.lua"
    local mod, err = M.loadfile(path)
    if type(mod) ~= "table" then
        return nil, err or (path .. " 必须 return 一个 table")
    end
    mod.name = mod.name or name
    mod.path = path
    self.mod[mod.name] = mod
    if type(mod.init) == "function" then
        pcall(mod.init, mod)
    end
    return mod
end

-- 启动一个 mod：接管画面与三个物理按键
function M.start_mod(name)
    local mod = self.mod[name]
    if not mod then
        return nil, "no such mod: " .. tostring(name)
    end
    if self.active_mod == name then
        return true
    end
    if self.active_mod then
        M.stop_mod(self.active_mod)
    end
    if type(mod.render) == "function" then
        if not ui.begin() then
            return nil, "display does not support canvas takeover"
        end
    end
    self.active_mod = name
    if type(mod.on_button) == "function" then
        for _, role in ipairs({ "inc", "dec", "confirm" }) do
            ui.bind_button(role, function(event)
                local ok, consumed = pcall(mod.on_button, role, event)
                if not ok then
                    sys.log("mod button error: " .. tostring(consumed), "e")
                    return true
                end
                return consumed ~= false
            end)
        end
    end
    if type(mod.on_start) == "function" then
        pcall(mod.on_start, mod)
    end
    return true
end

function M.stop_mod(name)
    if self.active_mod ~= name then
        return false
    end
    local mod = self.mod[name]
    for _, role in ipairs({ "inc", "dec", "confirm" }) do
        ui.unbind_button(role)
    end
    if type(mod and mod.render) == "function" then
        ui.finish()
    end
    if mod and type(mod.on_stop) == "function" then
        pcall(mod.on_stop, mod)
    end
    self.active_mod = nil
    return true
end

function M.scan_mods()
    for _, file in ipairs(fs.list("/mods")) do
        if #file > 8 and file:sub(-8) == ".mod.lua" then
            local name = M.stem(file, ".mod.lua")
            local _, err = M.load_mod(name)
            if err then
                sys.log("mod load failed: " .. name .. " -> " .. tostring(err), "e")
            end
        end
    end
    return self.mod
end

-- 周期回调：由固件以固定间隔调用，驱动当前 mod 的画面
function agent_mod_tick()
    local name = self.active_mod
    if not name then
        return
    end
    local mod = self.mod[name]
    if not mod or type(mod.render) ~= "function" then
        return
    end
    local size = ui.size()
    local ctx = {
        fill = function(color) ui.fill(color) end,
        pixel = function(x, y, color) ui.pixel(x, y, color) end,
        rect = function(x, y, w, h, color, filled) ui.rect(x, y, w, h, color, filled) end,
        text = function(x, y, text, color) ui.text(x, y, tostring(text), color) end,
        width = size.width,
        height = size.height,
    }
    local ok, err = pcall(mod.render, ctx)
    if not ok then
        sys.log("mod render error: " .. tostring(err), "e")
    else
        ui.flush()
    end
end

-- ---------------- 启动 ----------------

function agent_boot()
    sys.log("agent core " .. M.version, "i")
    M.scan_skills()
    M.scan_mods()

    -- 远端 MCP（电脑侧能力）：开机就尝试挂上，失败只记日志，不影响开机
    local ok, err = pcall(function()
        local remote = require_lib("mcp_remote")
        remote.autoload()
    end)
    if not ok then
        sys.log("mcp_remote autoload failed: " .. tostring(err), "w")
    end

    -- skill 可以声明开机要执行的命令
    for name, skill in pairs(self.skill) do
        local boot = skill.boot
        if boot then
            local commands = type(boot) == "table" and boot or {}
            for _, command in ipairs(commands) do
                local ok, out = pcall(agent_shell, command)
                if not ok then
                    sys.log("boot command failed (" .. name .. "): " .. tostring(out), "w")
                end
            end
        end
    end

    -- 插件默认不自启动：必须编译期打开开关，且插件自身声明 autostart
    local allow = sys.mod_autostart_enabled()
    if allow then
        for name, mod in pairs(self.mod) do
            if mod.autostart then
                sys.log("autostart mod: " .. name, "w")
                M.start_mod(name)
                break
            end
        end
    end
end

AGENT_CORE = M
return M
)LUA";
const size_t kAgentCoreLuaLen = sizeof(kAgentCoreLua) - 1;

const char kAgentShellLua[] = R"LUA(-- agent_shell.lua —— 设备侧 agent shell（可热更新）
--
-- 目标：把固件变成一个"命令很少、但可以自己长命令"的系统。
-- 固件里只有 Lua 运行时和几个原生能力（sys/fs/ui/gpio/net/mcp），
-- 所有命令都在这一个文件里用 Lua 实现，所以升级命令不需要重新编译固件。
--
-- 用法（模型侧）：self.agent.shell {"command": "ls /skills"}
-- 用法（脚本侧）：local out = agent_shell("gpio read 4")

local core = AGENT_CORE or require_lib("agent_core")

local buffer = {}

local function out(...)
    local parts = {}
    for i = 1, select("#", ...) do
        parts[#parts + 1] = tostring((select(i, ...)))
    end
    buffer[#buffer + 1] = table.concat(parts, "\t")
end

-- 覆盖面够用即可，不做 GNU 兼容
local function split(line)
    local args = {}
    for token in line:gmatch("%S+") do
        args[#args + 1] = token
    end
    return args
end

local function words(line)
    return { line:match("^(%S+)%s*(.*)$") }
end

-- ---------------- 命令实现 ----------------

local commands = {}

function commands.help()
    out("agent shell v" .. core.version .. "  （全部命令由 Lua 实现，可热更新）")
    out("")
    out("文件   ls [dir] | cat <file> | write <file> <text> | append <file> <text> | rm <path> | mkdir <dir> | df")
    out("系统   info | ps | free | time | sleep <ms> | reboot | log <text>")
    out("硬件   gpio scan | gpio read <pin> | gpio write <pin> <0|1> | gpio mode <pin> <in|out|in_pullup>")
    out("网络   ping <host> [port] | http <url> | dns <host>")
    out("界面   ui status <text> | ui notify <text> | ui message <role> <text> | ui emotion <name> | ui clear")
    out("组件   skill ls | skill run <name> [json] | skill reload")
    out("       mod ls | mod load <name> | mod run <name> | mod stop | mod reload")
    out("MCP    mcp ls | mcp call <tool> [json]")
    out("远端   remote ls | remote add <名字> <url> [token] | remote connect <名字> | remote call <名字> <工具> [json]")
    out("其它   echo <text> | json <text> | eval <lua code>")
end

function commands.ls(args)
    local dir = args[1] or "/"
    local items = fs.list(dir)
    if #items == 0 then
        out("(empty) " .. dir)
        return
    end
    for _, name in ipairs(items) do
        local path = (dir == "/" and "" or dir) .. "/" .. name
        if fs.isdir(path) then
            out("d      " .. name .. "/")
        else
            out(string.format("%-7d", fs.size(path)) .. name)
        end
    end
end

function commands.cat(args)
    if not args[1] then
        out("usage: cat <file>")
        return
    end
    local data, err = fs.read(args[1])
    if not data then
        out(err)
        return
    end
    out(data)
end

function commands.write(args)
    local path = args[1]
    local text = table.concat(args, " ", 2)
    if not path then
        out("usage: write <file> <text>")
        return
    end
    out(fs.write(path, text) and ("written " .. #text .. " bytes -> " .. path) or "write failed")
end

function commands.append(args)
    local path = args[1]
    if not path then
        out("usage: append <file> <text>")
        return
    end
    out(fs.append(path, table.concat(args, " ", 2) .. "\n") and "ok" or "failed")
end

function commands.rm(args)
    if not args[1] then
        out("usage: rm <path>")
        return
    end
    out(fs.remove(args[1]) and "removed" or "failed")
end

function commands.mkdir(args)
    out(args[1] and (fs.mkdir(args[1]) and "ok" or "failed") or "usage: mkdir <dir>")
end

function commands.df()
    local used, total = sys.filesystem().used, sys.filesystem().total
    local pct = total > 0 and math.floor(used * 100 / total) or 0
    out(string.format("%d / %d bytes  (%d%%)%s", used, total, pct,
        sys.filesystem().persistent and "" or "  [RAM 临时，掉电丢失]"))
end

function commands.info()
    local i = sys.info()
    out("chip model   " .. tostring(i.chip_model) .. "  cores=" .. tostring(i.cores))
    out("uptime       " .. tostring(i.uptime_s) .. "s")
    out("free heap    " .. tostring(i.free_heap))
    out("min heap     " .. tostring(i.min_free_heap))
    if i.free_psram then
        out("free psram   " .. tostring(i.free_psram))
    end
    out("lua heap     " .. tostring(i.lua_heap))
    out("lua          " .. tostring(i.lua_version))
    local w, h = ui.size().width, ui.size().height
    out("display      " .. w .. "x" .. h)
end

function commands.ps()
    out("不是 unix 进程表：设备上是任务（task）")
    out("agent_lua    运行 shell / skill / mod 的唯一 Lua 任务")
    out("main         xiaozhi 主事件循环")
    local active = core.active_mod
    out("active mod   " .. tostring(active or "none"))
end

function commands.free()
    local i = sys.info()
    out(string.format("heap %d free / psram %s", i.free_heap, tostring(i.free_psram or "n/a")))
    out("lua heap " .. tostring(i.lua_heap))
end

function commands.time()
    local t = os.date("*t")
    out(string.format("%04d-%02d-%02d %02d:%02d:%02d", t.year, t.month, t.day, t.hour, t.min, t.sec))
end

function commands.sleep(args)
    sys.delay(tonumber(args[1]) or 100)
    out("ok")
end

function commands.reboot()
    out("rebooting...")
    sys.reboot()
end

function commands.log(args)
    sys.log(table.concat(args, " "), "i")
    out("ok")
end

function commands.echo(args)
    out(table.concat(args, " "))
end

function commands.gpio(args)
    local sub = args[1]
    if sub == "scan" then
        local result = gpio.scan()
        local keys = {}
        for pin in pairs(result.levels) do
            keys[#keys + 1] = tonumber(pin)
        end
        table.sort(keys)
        for _, pin in ipairs(keys) do
            out(string.format("gpio%-3d %d", pin, result.levels[tostring(pin)]))
        end
    elseif sub == "read" then
        out(gpio.read(tonumber(args[2])))
    elseif sub == "write" then
        out(gpio.write(tonumber(args[2]), tonumber(args[3]) or 1) and "ok" or "failed")
    elseif sub == "mode" then
        out(gpio.mode(tonumber(args[2]), args[3] or "in") and "ok" or "failed")
    else
        out("usage: gpio scan|read <pin>|write <pin> <0|1>|mode <pin> <in|out|in_pullup>")
    end
end

function commands.ping(args)
    local host = args[1]
    if not host then
        out("usage: ping <host> [port]")
        return
    end
    local port = tonumber(args[2]) or 80
    local r, err = net.probe(host, port)
    if not r then
        out("ping failed: " .. tostring(err))
        return
    end
    out(string.format("%s:%d %s  %dms", host, port, r.ok and "ok" or "unreachable", r.ms))
end

function commands.http(args)
    if not args[1] then
        out("usage: http <url>")
        return
    end
    local r, err = net.http(args[1])
    if not r then
        out("http failed: " .. tostring(err))
        return
    end
    out("status " .. tostring(r.status))
    out(#r.body > 2000 and (r.body:sub(1, 2000) .. "...") or r.body)
end

function commands.dns(args)
    local ip, err = net.dns(args[1] or "")
    out(ip or ("dns failed: " .. tostring(err)))
end

function commands.ui(args)
    local sub = args[1]
    if sub == "status" then
        ui.status(table.concat(args, " ", 2))
    elseif sub == "notify" then
        ui.notify(table.concat(args, " ", 2))
    elseif sub == "message" then
        ui.message(args[2] or "assistant", table.concat(args, " ", 3))
    elseif sub == "emotion" then
        out(ui.emotion(args[2] or "neutral") and "ok" or "unsupported")
    elseif sub == "clear" then
        ui.clear()
        out("ok")
    else
        out("usage: ui status|notify|message|emotion|clear ...")
    end
end

function commands.skill(args)
    local sub = args[1]
    if sub == "ls" then
        local count = 0
        for name, skill in pairs(self.skill) do
            count = count + 1
            out(string.format("%-16s %s", name, skill.description or ""))
        end
        if count == 0 then
            out("(no skill) 把 <名字>.skill.lua 放进 /skills 即可")
        end
    elseif sub == "run" then
        local name = args[2]
        local skill = name and self.skill[name]
        if not skill then
            out("no such skill: " .. tostring(name))
            return
        end
        local payload = table.concat(args, " ", 3)
        local ok_args, parsed = pcall(json.decode, payload)
        local result = skill.run and skill.run(ok_args and parsed or payload)
        out(tostring(result))
    elseif sub == "reload" then
        core.scan_skills()
        out("reloaded")
    else
        out("usage: skill ls|run <name> [json]|reload")
    end
end

function commands.mod(args)
    local sub = args[1]
    if sub == "ls" then
        local count = 0
        for name, mod in pairs(self.mod) do
            count = count + 1
            out(string.format("%-16s %s%s", name, mod.description or "",
                core.active_mod == name and "   [running]" or ""))
        end
        if count == 0 then
            out("(no mod)")
        end
    elseif sub == "load" then
        local _, err = core.load_mod(args[2] or "")
        out(err or "loaded")
    elseif sub == "run" then
        local ok, err = core.start_mod(args[2] or "")
        out(ok and ("started " .. args[2]) or ("failed: " .. tostring(err)))
    elseif sub == "stop" then
        out(core.stop_mod(core.active_mod) and "stopped" or "no active mod")
    elseif sub == "reload" then
        core.scan_mods()
        out("reloaded")
    else
        out("usage: mod ls|load <name>|run <name>|stop|reload")
    end
end

function commands.mcp(args)
    local sub = args[1]
    if sub == "ls" then
        local tools = mcp.list()
        for _, tool in ipairs(tools) do
            out(string.format("%-28s %s", tool.name or "?", tool.description or ""))
        end
    elseif sub == "call" then
        local name = args[2]
        if not name then
            out("usage: mcp call <tool> [json]")
            return
        end
        local payload = table.concat(args, " ", 3)
        local args_table = {}
        if #payload > 0 then
            local ok, parsed = pcall(json.decode, payload)
            if not ok then
                out("invalid json: " .. tostring(parsed))
                return
            end
            args_table = parsed
        end
        local result, err = mcp.call(name, args_table)
        out(result and tostring(result) or ("mcp error: " .. tostring(err)))
    else
        out("usage: mcp ls|call <tool> [json]")
    end
end

function commands.remote(args)
    local sub = args[1]
    local remote = require_lib("mcp_remote")
    if sub == "ls" or sub == nil then
        local rows = remote.list()
        if #rows == 0 then
            out("(no remote) 用法: remote add <名字> <url> [token]")
            return
        end
        for _, item in ipairs(rows) do
            out(string.format("%-10s %-8s %s", item.name, item.attached and "attached" or "offline",
                item.url))
            if #item.tools > 0 then
                out("     tools: " .. table.concat(item.tools, ", "))
            end
        end
    elseif sub == "add" then
        local name, url, token = args[2], args[3], args[4]
        if not name or not url then
            out("usage: remote add <名字> <url> [token]")
            return
        end
        local ok, err = remote.add(name, url, token)
        out(ok and ("added " .. name) or tostring(err))
    elseif sub == "rm" then
        out(args[2] and (remote.remove(args[2]) and "removed" or "not found") or "usage: remote rm <名字>")
    elseif sub == "connect" then
        local name = args[2]
        if not name then
            out("usage: remote connect <名字>")
            return
        end
        local names, err = remote.connect(name)
        if not names then
            out("connect failed: " .. tostring(err))
        else
            out(string.format("attached %s (%d tools)", name, #names))
            out(table.concat(names, "\n"))
        end
    elseif sub == "detach" then
        out(args[2] and ("detached " .. remote.detach(args[2]) .. " tools") or "usage: remote detach <名字>")
    elseif sub == "call" then
        local name, tool = args[2], args[3]
        if not name or not tool then
            out("usage: remote call <名字> <工具> [json]")
            return
        end
        local payload = table.concat(args, " ", 4)
        local argv = {}
        if #payload > 0 then
            local ok, parsed = pcall(json.decode, payload)
            if not ok then
                out("invalid json: " .. tostring(parsed))
                return
            end
            argv = parsed
        end
        local text, err = remote.call(name, tool, argv)
        out(text or ("remote error: " .. tostring(err)))
    else
        out("usage: remote ls|add|rm|connect|detach|call")
    end
end

function commands.json(args)
    local text = table.concat(args, " ")
    local ok, value = pcall(json.decode, text)
    if not ok then
        out("invalid json")
        return
    end
    out(json.encode(value))
end

function commands.eval(args)
    local code = table.concat(args, " ")
    local chunk, err = load(code, "=eval")
    if not chunk then
        out(err)
        return
    end
    local results = { pcall(chunk) }
    if not results[1] then
        out("error: " .. tostring(results[2]))
        return
    end
    for i = 2, #results do
        out(tostring(results[i]))
    end
end

function commands.require(args)
    local lib = args[1]
    if not lib then
        out("usage: require <lib>")
        return
    end
    local ok, value = pcall(require_lib, lib)
    out(ok and ("loaded " .. lib) or tostring(value))
end

-- ---------------- 调度 ----------------

function agent_shell(line)
    buffer = {}
    line = tostring(line or "")
    line = line:gsub("^%s+", ""):gsub("%s+$", "")
    if line == "" then
        return ""
    end

    local name, rest = line:match("^(%S+)%s*(.*)$")
    local handler = commands[name]
    if handler == nil then
        out("未知命令: " .. tostring(name) .. "   （help 查看可用命令）")
    else
        local ok, err = pcall(handler, split(rest))
        if not ok then
            out("命令执行出错: " .. tostring(err))
        end
    end
    return table.concat(buffer, "\n")
end

-- 给模型看的 skill 清单（JSON）
function agent_skills_json()
    local list = {}
    for name, skill in pairs(self.skill) do
        list[#list + 1] = {
            name = name,
            description = skill.description or "",
            version = skill.version or "",
            has_mcp_schema = skill.mcp ~= nil,
        }
    end
    table.sort(list, function(a, b) return a.name < b.name end)
    return json.encode(list)
end

function agent_skill_run(name, args_json)
    local skill = self.skill[name]
    if not skill then
        return "no such skill: " .. tostring(name)
    end
    if type(skill.run) ~= "function" then
        return "skill has no run(): " .. tostring(name)
    end
    local payload = args_json
    if type(payload) == "string" then
        local ok, parsed = pcall(json.decode, payload)
        if ok then
            payload = parsed
        end
    end
    local ok, result = pcall(skill.run, payload)
    if not ok then
        return "skill error: " .. tostring(result)
    end
    if type(result) == "table" then
        return json.encode(result)
    end
    return tostring(result)
end

function agent_mods_json()
    local list = {}
    for name, mod in pairs(self.mod) do
        list[#list + 1] = {
            name = name,
            description = mod.description or "",
            autostart = mod.autostart == true,
            running = core.active_mod == name,
        }
    end
    table.sort(list, function(a, b) return a.name < b.name end)
    return json.encode(list)
end

-- 固件侧 RunSkill 用单参数调用（参数拆成"名字\n参数"），这里还原成两次调用
function __agent_skill_run_bridge(payload)
    payload = tostring(payload or "")
    local name, rest = payload:match("^([^\n]*)\n?(.*)$")
    return agent_skill_run(name, rest or "")
end

SHELL = commands
return { commands = commands }
)LUA";
const size_t kAgentShellLuaLen = sizeof(kAgentShellLua) - 1;

const char kMcpRemoteLua[] = R"LUA(-- mcp_remote.lua —— 把远端 MCP 服务端（电脑侧能力）挂成本机工具
--
-- 设备本身是 MCP server（云端/模型直接调 self.*）。这个库让设备同时当
-- MCP client：连上电脑上的 xiaozhi-pc-mcp，把对方的工具注册成本机的
-- self.<前缀>.<工具>，模型看起来就像设备自己长了“电脑的手”。
--
-- 因为注册走的是 mcp.register（动态工具），handler 又回到 Lua，
-- 所以升级工具只要换 Lua 文件或换服务端配置，不需要重新 OTA 固件。
--
-- 用法：
--   require_lib("mcp_remote").add("pc", "http://192.168.1.10:7799/mcp", "token")
--   require_lib("mcp_remote").connect("pc")

local M = { version = "0.1.0" }

local CORE = AGENT_CORE
local STATE_PATH = "/var/remotes.json"
local REQUEST_TIMEOUT_MS = 20000

local remotes = {}   -- prefix -> { url, token, next_id, tools, local_names }
local registered = {} -- prefix -> { [local_name] = true }

-- ---------------- 存储 ----------------

local function load_state()
    local raw = fs.read(STATE_PATH)
    if not raw or raw == "" then
        return
    end
    local ok, data = pcall(json.decode, raw)
    if not ok or type(data) ~= "table" then
        return
    end
    for _, item in ipairs(data) do
        if item.name and item.url then
            remotes[item.name] = {
                url = item.url,
                token = item.token or "",
                next_id = 0,
                tools = {},
            }
        end
    end
end

local function save_state()
    local list = {}
    for name, remote in pairs(remotes) do
        list[#list + 1] = { name = name, url = remote.url, token = remote.token or "" }
    end
    table.sort(list, function(a, b) return a.name < b.name end)
    fs.write(STATE_PATH, json.encode(list))
end

-- ---------------- 传输 ----------------

local function endpoint(remote)
    if remote.token and remote.token ~= "" then
        local sep = remote.url:find("?", 1, true) and "&" or "?"
        return remote.url .. sep .. "token=" .. remote.token
    end
    return remote.url
end

-- 有些服务端会回 SSE（data: {...}），这里做个兼容
local function unwrap(body)
    if body == nil or body == "" then
        return nil
    end
    if body:sub(1, 5) == "data:" or body:find("\ndata:", 1, true) then
        local last = nil
        for line in body:gmatch("[^\r\n]+") do
            local payload = line:match("^data:%s*(.*)$")
            if payload and payload ~= "" then
                last = payload
            end
        end
        return last
    end
    return body
end

local function rpc(remote, method, params)
    remote.next_id = (remote.next_id or 0) + 1
    local request = { jsonrpc = "2.0", id = remote.next_id, method = method }
    if params ~= nil then
        request.params = params
    end
    local body = json.encode(request)
    local headers = {
        ["Content-Type"] = "application/json",
        ["Accept"] = "application/json, text/event-stream",
    }
    local response, err = net.http(endpoint(remote), "POST", body, headers, REQUEST_TIMEOUT_MS)
    if not response then
        return nil, "transport: " .. tostring(err)
    end
    if response.status ~= 200 then
        return nil, "http " .. tostring(response.status) .. ": " .. tostring(response.body or "")
    end
    local text = unwrap(response.body)
    local ok, decoded = pcall(json.decode, text or "")
    if not ok or type(decoded) ~= "table" then
        return nil, "bad json response: " .. tostring(text)
    end
    if decoded.error then
        return nil, "rpc " .. tostring(decoded.error.code) .. ": " .. tostring(decoded.error.message)
    end
    return decoded.result
end

-- ---------------- 工具注册 ----------------

local function tool_suffix(prefix, remote_name)
    local short = tostring(remote_name)
    local head = prefix .. "."
    if short:sub(1, #head) == head then
        short = short:sub(#head + 1)
    end
    short = short:gsub("[^%w_]", "_")
    return short
end

local function params_from_schema(input_schema)
    local params = {}
    if type(input_schema) ~= "table" or type(input_schema.properties) ~= "table" then
        return params
    end
    local required = {}
    for _, name in ipairs(input_schema.required or {}) do
        required[name] = true
    end
    for name, spec in pairs(input_schema.properties) do
        local kind = spec.type
        local item = { name = name }
        if kind == "integer" then
            item.type = "integer"
        elseif kind == "number" then
            item.type = "number"
        elseif kind == "boolean" then
            item.type = "boolean"
        else
            item.type = "string"
        end
        -- 动态属性清单没有“必填”概念，统一给个空默认更稳
        if not required[name] then
            if item.type == "boolean" then
                item.default = false
            elseif item.type == "string" then
                item.default = ""
            elseif item.type == "integer" then
                item.default = 0
            else
                item.default = 0
            end
        end
        params[#params + 1] = item
    end
    table.sort(params, function(a, b) return a.name < b.name end)
    return params
end

function M.call(prefix, tool, args)
    local remote = remotes[prefix]
    if not remote then
        return nil, "no such remote: " .. tostring(prefix)
    end
    local result, err = rpc(remote, "tools/call", { name = tool, arguments = args or {} })
    if not result then
        return nil, err
    end
    local parts = {}
    for _, item in ipairs(result.content or {}) do
        if type(item) == "table" and item.text then
            parts[#parts + 1] = item.text
        end
    end
    local text = table.concat(parts, "\n")
    if result.isError then
        return nil, text ~= "" and text or "remote tool failed"
    end
    return text
end

function M.connect(prefix)
    local remote = remotes[prefix]
    if not remote then
        return nil, "no such remote: " .. tostring(prefix)
    end

    local init, err = rpc(remote, "initialize", {
        protocolVersion = "2025-06-18",
        capabilities = {},
        clientInfo = { name = "xiaozhi-agent", version = CORE and CORE.version or "0" },
    })
    if not init then
        return nil, err
    end
    -- 规范要求初始化后发一条通知，服务端可以不回
    rpc(remote, "notifications/initialized", {})

    local listed, list_err = rpc(remote, "tools/list", {})
    if not listed then
        return nil, list_err
    end

    -- 重新连接时先清掉上次注册的
    M.detach(prefix)

    local names = {}
    for _, tool in ipairs(listed.tools or {}) do
        local tool_name = tostring(tool.name or "")
        if tool_name ~= "" then
            local local_name = "self." .. prefix .. "." .. tool_suffix(prefix, tool_name)
            local captured = tool_name
            CORE.register_mcp(local_name, {
                description = tool.description or ("远端工具 " .. tool_name),
                params = params_from_schema(tool.inputSchema),
                handler = function(args)
                    local text, call_err = M.call(prefix, captured, args)
                    if not text then
                        error(call_err or "remote call failed", 0)
                    end
                    return text
                end,
            })
            registered[prefix] = registered[prefix] or {}
            registered[prefix][local_name] = true
            names[#names + 1] = local_name
        end
    end
    remote.tools = names
    return names
end

function M.detach(prefix)
    local names = registered[prefix]
    if not names then
        return 0
    end
    local count = 0
    for local_name in pairs(names) do
        CORE.unregister_mcp(local_name)
        count = count + 1
    end
    registered[prefix] = nil
    if remotes[prefix] then
        remotes[prefix].tools = {}
    end
    return count
end

-- ---------------- 管理入口 ----------------

function M.add(prefix, url, token)
    if not prefix or not url then
        return nil, "usage: add <prefix> <url> [token]"
    end
    remotes[prefix] = { url = url, token = token or "", next_id = 0, tools = {} }
    save_state()
    return true
end

function M.remove(prefix)
    M.detach(prefix)
    if remotes[prefix] == nil then
        return false
    end
    remotes[prefix] = nil
    save_state()
    return true
end

function M.list()
    local rows = {}
    for name, remote in pairs(remotes) do
        rows[#rows + 1] = {
            name = name,
            url = remote.url,
            tools = remote.tools or {},
            attached = registered[name] ~= nil,
        }
    end
    table.sort(rows, function(a, b) return a.name < b.name end)
    return rows
end

-- 开机把 /var/remotes.json 里登记过的都连一遍；连不上不阻塞启动
function M.autoload()
    load_state()
    for name in pairs(remotes) do
        local ok, result, err = pcall(M.connect, name)
        if not ok then
            sys.log("remote " .. name .. " attach error: " .. tostring(result), "w")
        elseif not result then
            sys.log("remote " .. name .. " attach failed: " .. tostring(err), "w")
        end
    end
end

return M
)LUA";
const size_t kMcpRemoteLuaLen = sizeof(kMcpRemoteLua) - 1;

const char kSkillSysmonLua[] = R"LUA(-- sysmon.skill.lua —— 示例技能：读取设备状态并给出简报
--
-- 技能就是一个返回 table 的 Lua 文件，放在 /skills/<名字>.skill.lua。
-- 装载后挂在 self.skill["sysmon"]，模型可以用
--   self.agent.shell {"command": "skill run sysmon"}
-- 或
--   self.agent.skill.run {"name": "sysmon", "args": "{}"}
-- 来调用。

return {
    name = "sysmon",
    description = "读取堆内存、屏幕、运行时长，返回一句设备健康简报",
    version = "0.1.0",

    -- 可选：开机要执行的 shell 命令
    boot = {},

    run = function(args)
        local info = sys.info()
        local screen = ui.size()
        local lua_kb = math.floor((info.lua_heap or 0) / 1024)
        local heap_kb = math.floor((info.free_heap or 0) / 1024)

        local level = "正常"
        if heap_kb < 40 then
            level = "内存偏紧"
        end

        local text = string.format(
            "%s｜可用堆 %d KB，Lua 占用 %d KB，屏幕 %dx%d，已运行 %d 分钟",
            level, heap_kb, lua_kb, screen.width, screen.height,
            math.floor((info.uptime_s or 0) / 60))

        return {
            ok = true,
            level = level,
            free_heap_kb = heap_kb,
            lua_heap_kb = lua_kb,
            screen = { screen.width, screen.height },
            summary = text,
        }
    end,
}
)LUA";
const size_t kSkillSysmonLuaLen = sizeof(kSkillSysmonLua) - 1;

const char kModConsoleLua[] = R"LUA(-- console.mod.lua —— 示例插件：用 Lua 重画小智的界面
--
-- 插件能力（比技能高一级）：
--   * render(ctx)      接管整块屏幕，自己画（ctx 提供 fill/pixel/rect/text 与宽高）
--   * on_button(role, event)  接管 增大(inc) / 减小(dec) / 确定(confirm)
--   * autostart        默认 false；只有编译期打开 CONFIG_AGENT_MOD_ALLOW_AUTOSTART
--                      且这里是 true 时才会开机自启（有循环崩溃风险，属开发者选项）
--
-- 装载方式：self.agent.mod.load {"name": "console"}
-- 启动方式：self.agent.mod.run  {"name": "console"}

local pages = { "STATUS", "GPIO", "CLOCK" }

return {
    name = "console",
    description = "演示插件：自定义绘制 + 三个按键接管",
    autostart = false,

    -- 状态放在模块里，切页/刷新都靠它
    page = 1,
    blink = 0,

    init = function(self_mod)
        self_mod.page = 1
    end,

    render = function(ctx)
        local page = pages[console_page or 1] or pages[1]
        ctx.fill(0x001018)

        -- 顶部标题条
        ctx.rect(0, 0, ctx.width, 24, 0x0A3050)
        ctx.text(6, 4, "AGENT / " .. page, 0x8FE3FF)

        if page == "STATUS" then
            local info = sys.info()
            ctx.text(6, 40, "heap  " .. math.floor((info.free_heap or 0) / 1024) .. " KB", 0xE0E0E0)
            ctx.text(6, 60, "lua   " .. math.floor((info.lua_heap or 0) / 1024) .. " KB", 0xE0E0E0)
            ctx.text(6, 80, "up    " .. math.floor((info.uptime_s or 0) / 60) .. " min", 0xE0E0E0)
        elseif page == "GPIO" then
            local scan = gpio.scan()
            local y = 36
            local shown = 0
            for pin = 0, 20 do
                local value = scan.levels[tostring(pin)]
                if value ~= nil then
                    ctx.rect(6, y, 10, 10, value == 1 and 0x33FF88 or 0x223344)
                    ctx.text(24, y - 2, "GPIO" .. pin .. " = " .. value, 0xC0C0C0)
                    y = y + 16
                    shown = shown + 1
                    if shown >= 8 then
                        break
                    end
                end
            end
        else
            local t = os.date("*t")
            ctx.text(6, 44, string.format("%02d:%02d:%02d", t.hour, t.min, t.sec), 0xFFFFFF)
            ctx.text(6, 74, os.date("%Y-%m-%d"), 0x9AA0A6)
        end

        -- 底部提示
        ctx.text(6, ctx.height - 20, "inc/dec 翻页   confirm 返回原生界面", 0x6A7A8A)
    end,

    on_button = function(role, event)
        if event ~= "click" then
            return true  -- 长按/双击这里不处理，但也别让它落到原生逻辑
        end
        if role == "inc" then
            console_page = math.min(#pages, (console_page or 1) + 1)
            return true
        elseif role == "dec" then
            console_page = math.max(1, (console_page or 1) - 1)
            return true
        elseif role == "confirm" then
            -- 交还给原生界面
            AGENT_CORE.stop_mod("console")
            return true
        end
        return false
    end,
}
)LUA";
const size_t kModConsoleLuaLen = sizeof(kModConsoleLua) - 1;

const char kRuntimeShellLua[] = R"LUA(-- /runtime/shell.lua —— v2 调度器
--
-- 设计原则：builtin 越少越好，其余全部是 /runtime/tools/<name>.lua。
--   删掉一个工具文件 = 删掉一条命令；不需要重编译、不需要改这里。
--
-- 工具契约：
--   /runtime/tools/ping.lua  →  return { name="ping", usage="ping <host>[:port]",
--                                        run=function(rest, ctx) ... end }
--   ctx.argv  已切好的参数表    ctx.out  输出函数（默认 print → 进 Job 捕获缓冲）
--   run 返回 string 会输出；返回 number 作为退出码；返回值直接透传给 sys.exec 调用者。

local M = { version = "2.0.0" }
-- v1 的 agent_shell（命令集）在 v2 里当兜底：v2 只负责 tools 索引与执行
local legacy_shell = rawget(_G, "agent_shell")
local TOOLS_DIR = "/runtime/tools"
local MAX_TOOLS_CACHE = 32

local tool_cache = {}   -- name -> tool table
local tool_order = {}

local function split_args(s)
    local t = {}
    for w in tostring(s or ""):gmatch("%S+") do t[#t + 1] = w end
    return t
end

local function tool_path(name)
    if sys.which then
        local p = sys.which(name)
        if p then return p end
    end
    return TOOLS_DIR .. "/" .. name .. ".lua"
end

local function load_tool(name)
    if tool_cache[name] then return tool_cache[name] end
    -- 先判存在，避免把"命令不存在"报成 loader 的 ENOENT
    if sys.which and not sys.which(name) then
        return nil, "no such tool: " .. name
    end
    local path = tool_path(name)
    local ok, mod = pcall(sys.exec, path)
    if not ok then return nil, tostring(mod) .. " (" .. path .. ")" end
    if type(mod) ~= "table" then
        return nil, "bad tool " .. path .. ": chunk must return a table"
    end
    if type(mod.run) ~= "function" then
        return nil, "bad tool " .. path .. ": missing run()"
    end
    mod.path = path
    mod.name = mod.name or name
    if #tool_order < MAX_TOOLS_CACHE then tool_order[#tool_order + 1] = name end
    tool_cache[name] = mod
    return mod
end

-- ---------------------------------------------------------------- builtins

local builtin = {}

function builtin.help(rest, ctx)
    local lines = { "xiaozhi-runtime " .. M.version .. " (builtin / tools)", "" }
    local names = {}
    for k in pairs(builtin) do names[#names + 1] = k end
    table.sort(names)
    lines[#lines + 1] = "[builtin] " .. table.concat(names, "  ")
    lines[#lines + 1] = "[builtin] exec <lua-path> [args...]   按完整路径执行 Lua"
    lines[#lines + 1] = "[builtin] run|view|save <name>        跑/看/存 .lsh 脚本（save -l 列、save -n 新建）"
    lines[#lines + 1] = "[builtin] boot                        执行 /sys/boot.lsh 并写 boot.done"

    local list = sys.tools and sys.tools() or {}
    if #list == 0 then
        lines[#lines + 1] = "(no tools in " .. TOOLS_DIR .. ")"
    else
        lines[#lines + 1] = "[tools]   " .. table.concat(list, "  ")
        for _, n in ipairs(list) do
            local t = load_tool(n)
            local usage = (t and t.usage) or "(load failed)"
            lines[#lines + 1] = "  " .. n .. string.rep(" ", math.max(2, 10 - #n)) .. usage
        end
    end
    ctx.out(table.concat(lines, "\n"))
    return 0
end

function builtin.tools(rest, ctx)
    local list = sys.tools and sys.tools() or {}
    if #list == 0 then
        ctx.out("(empty) " .. TOOLS_DIR)
        return 0
    end
    for _, n in ipairs(list) do
        ctx.out(string.format("%-12s %s", n, tool_path(n)))
    end
    return 0
end

function builtin.exec(rest, ctx)
    local argv = split_args(rest)
    if #argv == 0 then
        ctx.out("usage: exec <absolute.lua> [args...]")
        return 2
    end
    local path = argv[1]
    -- table.unpack 必须直接放在实参位置才会展开多值
    local res = sys.exec(path, table.unpack(argv, 2))

    -- 文件本身返回 function 时，把它当入口再调一次（chunk 只返回入口的写法很常见）
    if type(res) == "function" then
        local ok2, r2 = pcall(res, table.unpack(argv, 2))
        if not ok2 then return "exec: " .. tostring(r2) end
        res = r2
    end

    -- 文件返回的是规范工具表（有 run）→ 当成命令跑一次，符合"exec xx.lua 就是执行它"的直觉
    if type(res) == "table" and type(res.run) == "function" then
        local args = rest:match("^%S+%s*(.*)$") or ""
        local out = res.run(args, { out = ctx.out, argv = split_args(args), shell = M })
        if type(out) == "string" then ctx.out(out) end
        return type(out) == "number" and out or 0
    end
    if type(res) == "string" then ctx.out(res) end
    return 0
end

-- ---------------------------------------------------------------- 查看 / 运行 / 保存
-- .lsh 是行式 shell 脚本：空行与 # 开头跳过，其余每行交给调度器本身执行。
-- 存放 /runtime/shell/（可删除，整盘替换不丢）。
local SHELL_DIR = "/runtime/shell"
local MEM_FILE = "/data/mem/notes.jsonl"

local function ensure_dir(p)
    if rt and rt.fs and rt.fs.mkdir then pcall(rt.fs.mkdir, p) end
end

local function lsh_path(name)
    if name:match("^/") then return name end
    if name:match("%.lsh$") or name:match("%.lua$") then return SHELL_DIR .. "/" .. name end
    return SHELL_DIR .. "/" .. name .. ".lsh"
end

local function list_lsh()
    local out = {}
    if not (rt and rt.fs) then return out end
    local ok, items = pcall(rt.fs.list, SHELL_DIR)
    if not ok or type(items) ~= "table" then return out end
    for _, it in ipairs(items) do
        local name = (type(it) == "table") and it.name or it
        if type(name) == "string" and name:match("%.lsh$") then out[#out + 1] = name end
    end
    table.sort(out)
    return out
end

-- 逐行执行 .lsh，返回 nil/错误串；out 用来回显每行
local function run_lsh_text(path, text, out)
    local n, failed = 0, nil
    for line in (text .. "\n"):gmatch("(.-)\n") do
        local s = line:gsub("\r", ""):match("^%s*(.-)%s*$")
        if s ~= "" and s:sub(1, 1) ~= "#" then
            n = n + 1
            if out then out(string.format("[%d] %s", n, s)) end
            local rc = M.run(s, out)
            if rc ~= 0 then
                failed = string.format("%s:%d rc=%d", path, n, rc)
                break
            end
        end
    end
    if failed then return nil, failed end
    return n
end

-- 解析 run 的目标：先当工具名（/runtime/tools/x.lua），再当 /runtime/shell 里的脚本
local function resolve_target(name)
    if name:find("/", 1, true) then return name end
    if sys.which then
        local p = sys.which(name)
        if p then return p end
    end
    local base = SHELL_DIR .. "/" .. name
    if rt and rt.fs and rt.fs.exists then
        for _, cand in ipairs({ base, base .. ".lsh", base .. ".lua" }) do
            if rt.fs.exists(cand) then return cand end
        end
    end
    if name:match("%.lua$") or name:match("%.lsh$") then return base end
    return base .. ".lsh"
end

function builtin.run(rest, ctx)
    local target = ctx.argv[1]
    if not target then return "usage: run <name|path> [args...]    .lsh 逐行跑，.lua 交给 sys.exec" end
    local path = resolve_target(target)

    if path:match("%.lua$") then
        local ok, res = pcall(sys.exec, path, table.unpack(ctx.argv, 2))
        if not ok then return "run: " .. tostring(res) end
        if type(res) == "string" then ctx.out(res) end
        return 0
    end

    local ok, text = pcall(rt.fs.read, path)
    if not ok then return "run: " .. tostring(text) end
    local n, err = run_lsh_text(path, text, ctx.out)
    if not n then return "run: " .. err end
    ctx.out(string.format("(done, %d lines)", n))
    return 0
end

function builtin.view(rest, ctx)
    local name = ctx.argv[1]
    if not name then return "usage: view <name|path>    看工具或 .lsh 的源码（带行号）" end

    local path
    if name:match("^/") then
        path = name
    else
        path = (sys.which and sys.which(name)) or lsh_path(name)
    end
    if path:find("/sys/prompt", 1, true) then
        return "view: /sys/prompt.lua 受保护——agent 只能通过 self.sys.prompt 取渲染后的提示词"
    end

    local ok, text = pcall(rt.fs.read, path)
    if not ok then return "view: " .. tostring(text) end
    local buf, i = {}, 0
    for line in (tostring(text) .. "\n"):gmatch("(.-)\n") do
        i = i + 1
        buf[#buf + 1] = string.format("%4d  %s", i, line)
    end
    ctx.out(string.format("%s (%d lines)", path, i))
    return table.concat(buf, "\n")
end

function builtin.save(rest, ctx)
    ensure_dir(SHELL_DIR)
    local first = ctx.argv[1]
    if not first or first == "-l" then
        local l = list_lsh()
        if #l == 0 then return "(no .lsh in " .. SHELL_DIR .. ")" end
        local buf = {}
        for _, n in ipairs(l) do buf[#buf + 1] = "  " .. n end
        return table.concat(buf, "\n")
    end

    if first == "-n" then
        local name = ctx.argv[2]
        if not name then return "usage: save -n <name>    新建/清空脚本" end
        local path = lsh_path(name)
        rt.fs.write(path, "# /runtime/shell/" .. name .. "\n")
        return "created " .. path
    end

    -- save <name> <command...>   追加一行
    local name = first
    local body = rest:match("^%S+%s*(.*)$") or ""
    if body == "" then return "usage: save <name> <command...> | save -n <name> | save -l" end
    local path = lsh_path(name)
    if not (rt.fs.exists and rt.fs.exists(path)) then
        rt.fs.write(path, "# /runtime/shell/" .. name .. "\n")
    end
    rt.fs.append(path, body .. "\n")
    return "appended to " .. path .. " : " .. body
end

function builtin.boot(rest, ctx)
    local text, err = M.boot_script(ctx.out)
    if not text then return "boot: " .. tostring(err) end
    return text
end

-- ---------------------------------------------------------------- 开机自启脚本
-- /sys/boot.lsh：设备上没有推送通道，所以开机命令只标记 pending，
-- 必须由 agent 主动调一次（MCP self.sys.boot）才执行并回写结果。
function M.boot_script(out)
    out = out or print
    if not (rt and rt.fs) then return nil, "rt.fs 缺失" end
    local pending = rt.boot_pending and rt.boot_pending()
    local has = rt.fs.exists and rt.fs.exists("/sys/boot.lsh")
    if not has then return "(no /sys/boot.lsh)" end
    if not pending then return "(boot script already acked: /sys/boot.done)" end

    local ok, text = pcall(rt.fs.read, "/sys/boot.lsh")
    if not ok then return nil, tostring(text) end

    out("== boot.lsh ==")
    local n, err = run_lsh_text("/sys/boot.lsh", text, out)
    local stamp = string.format("%d", (sys.millis and sys.millis() or 0))
    if n then
        pcall(rt.fs.write, "/sys/boot.done", "ok " .. stamp .. " lines=" .. n .. "\n")
        out(string.format("(boot done, %d lines)", n))
        return table.concat({ "(boot.lsh executed, " .. n .. " lines)", "" }, "\n")
    end
    pcall(rt.fs.write, "/sys/boot.done", "fail " .. stamp .. " " .. tostring(err) .. "\n")
    out("(boot failed: " .. tostring(err) .. ")")
    return nil, err
end

-- ---------------------------------------------------------------- 本地环回记忆
-- agent 把工具结果/结论写进来，下次开机能 tail 回来，当"跨会话记忆"用。
local function mem_append(text)
    ensure_dir("/data/mem")
    local stamp = os.time and os.date("%Y-%m-%dT%H:%M:%S") or "?"
    local line = stamp .. "\t" .. tostring(text):gsub("[\r\n]+", " ") .. "\n"
    if rt.fs.append then
        local ok, err = pcall(rt.fs.append, MEM_FILE, line)
        if not ok then return nil, tostring(err) end
    end
    return true
end

local function mem_tail(n)
    local ok, text = pcall(rt.fs.read, MEM_FILE)
    if not ok then return {} end
    local all = {}
    for line in (tostring(text) .. "\n"):gmatch("(.-)\n") do
        if line ~= "" then all[#all + 1] = line end
    end
    local out = {}
    local from = math.max(1, #all - (n or 10) + 1)
    for i = from, #all do out[#out + 1] = all[i] end
    return out
end

-- 给 MCP 用的全局桥
function __agent_mem_note(text)
    local ok, err = mem_append(text)
    if not ok then return "mem add failed: " .. tostring(err) end
    return "noted (" .. #mem_tail(1000000) .. " 条已记)"
end

function __agent_mem_tail(n)
    local lines = mem_tail(tonumber(n) or 10)
    if #lines == 0 then return "(empty memory)" end
    return table.concat(lines, "\n")
end

function __agent_mem_clear()
    if rt.fs.write then pcall(rt.fs.write, MEM_FILE, "") end
    return "memory cleared"
end

function agent_sys_boot()
    local text = M.boot_script(print)
    return text or "(boot pending)"
end
-- ---------------------------------------------------------------- dispatch

-- 统一的返回值语义：string → out；number → 当退出码；其它 → 忽略
local function emit(res, out)
    if type(res) == "string" then
        if res ~= "" then out(res) end
        return 0
    end
    if type(res) == "number" then return res end
    return 0
end

function M.run(line, out)
    out = out or print
    line = tostring(line or ""):gsub("^%s+", ""):gsub("%s+$", "")
    if line == "" then return 0 end

    local name, rest = line:match("^(%S+)%s*(.*)$")
    local ctx = { out = out, argv = split_args(rest) }

    if builtin[name] then
        local ok, res = pcall(builtin[name], rest, ctx)
        if not ok then
            out("error: " .. tostring(res))
            return 1
        end
        return emit(res, out)   -- 注意：以前这里直接 return，builtin 返回的字符串会被吃掉
    end

    local on_disk = (sys.which and sys.which(name)) or nil
    local tool, err = load_tool(name)
    if not tool then
        -- 文件在、但内容坏了：明确报错，不要假装成 legacy 命令跑掉
        if not on_disk and type(legacy_shell) == "function" then
            -- 没有对应工具：交给 v1 命令集兜底（skill/mod/net/mcp 等仍在那边）
            local ok, res = pcall(legacy_shell, line)
            if not ok then
                out("error: " .. tostring(res))
                return 1
            end
            if type(res) == "string" and res ~= "" then
                out(res)
                return 0
            end
        end
        out("error: " .. tostring(err))
        return on_disk and 1 or 127
    end

    local ok, res = pcall(tool.run, rest, ctx)
    if not ok then
        out("error: " .. tostring(res))
        return 1
    end
    return emit(res, out)
end

-- 给 MCP / agent.kernel.exec 用的批量接口：跑多行，返回聚合文本
function M.capture(cmdline)
    local buf = {}
    local rc = M.run(cmdline, function(s) buf[#buf + 1] = tostring(s) end)
    return table.concat(buf, "\n"), rc
end

function M.reload()
    tool_cache = {}
    tool_order = {}
    return true
end

local function entry(cmdline)
    return (M.capture(cmdline))
end

_G.agent_shell_entry = entry
_G.agent_shell_api = M
-- v1 的 Agent::Shell() 与 MCP self.agent.shell 是"全局函数 + 命令行字符串"，保持这个约定
_G.agent_shell = entry
return M
)LUA";
const size_t kRuntimeShellLuaLen = sizeof(kRuntimeShellLua) - 1;

const char kToolPingLua[] = R"LUA(-- /runtime/tools/ping.lua  v2
-- 连通性探测。设备没有 raw ICMP socket，走 net.probe（lwIP TCP connect RTT）。
-- 端口策略：显式写 :port 就用它；否则依次试 80 / 443 / 53，第一个连通即算通。
local M = { name = "ping", usage = "ping <host>[:port] [count]   (TCP RTT: 80/443/53)" }

local PROBE_PORTS = { 80, 443, 53 }

local function split_hostport(s)
    local host, port = s:match("^([%w%.%-_]+):(%d+)$")
    if host then return host, tonumber(port) end
    host = s:match("^([%w%.%-_]+)") or s
    return host, nil
end

local function probe_once(host, fixed_port)
    if fixed_port then
        local ok, res = pcall(net.probe, host, fixed_port, 2500)
        if not ok then return false, tostring(res), fixed_port end
        local good = type(res) == "table" and res.ok and res.ms and res.ms < 2400
        return good, res, fixed_port
    end
    local last
    for _, p in ipairs(PROBE_PORTS) do
        local ok, res = pcall(net.probe, host, p, 2500)
        if ok and type(res) == "table" and res.ok and res.ms and res.ms < 2400 then
            return true, res, p
        end
        last = ok and res or { ok = false, err = tostring(res) }
    end
    return false, last, fixed_port
end

function M.run(rest, ctx)
    local target = ctx.argv[1]
    if not target then return "usage: " .. M.usage end
    local count = tonumber(ctx.argv[2]) or 3
    if count > 20 then count = 20 end

    local host, port = split_hostport(target)
    local ip = "?"
    local okdns, resolved = pcall(net.dns, host)
    if okdns and type(resolved) == "string" then ip = resolved end

    local lines = { string.format("PING %s (%s) x%d  tcp-rtt", host, ip, count) }
    local ok_n, sum, min, max, used_port = 0, 0, nil, nil, nil

    for i = 1, count do
        local ok, res, p = probe_once(host, port)
        if ok then
            ok_n = ok_n + 1
            used_port = p
            local dt = res.ms
            sum = sum + dt
            min = (min == nil or dt < min) and dt or min
            max = (max == nil or dt > max) and dt or max
            lines[#lines + 1] = string.format("  seq=%d time=%dms port=%d", i, dt, p)
        else
            local why = type(res) == "table" and (res.err or ("port " .. tostring(res.port or "?"))) or tostring(res)
            lines[#lines + 1] = string.format("  seq=%d timeout: %s", i, why)
        end
        if i < count and sys.delay then sys.delay(120) end
    end

    if ok_n > 0 then
        lines[#lines + 1] = string.format("--- %s %d/%d ok, rtt min/avg/max = %d/%d/%d ms (port %s)",
            ip, ok_n, count, min, math.floor(sum / ok_n), max, tostring(used_port))
        return table.concat(lines, "\n")
    end
    lines[#lines + 1] = string.format("--- 0/%d ok (host unreachable from device)", count)
    return table.concat(lines, "\n")
end

return M
)LUA";
const size_t kToolPingLuaLen = sizeof(kToolPingLua) - 1;

const char kToolLsLua[] = R"LUA(-- /runtime/tools/ls.lua
local M = { name = "ls", usage = "ls [path]   默认 /runtime" }

function M.run(rest, ctx)
    local path = ctx.argv[1] or "/runtime"
    local ok, list = pcall(rt.fs.list, path)
    if not ok then return "ls: " .. tostring(list) end
    if type(list) ~= "table" then return "ls: " .. path .. ": " .. tostring(list) end

    local out = {}
    for _, it in ipairs(list) do
        if type(it) == "string" then
            out[#out + 1] = it
        else
            local kind = it.type or (it.dir and "dir" or "file")
            out[#out + 1] = string.format("%-5s %8s  %s", tostring(kind),
                it.size and tostring(it.size) or "-", tostring(it.name or "?"))
        end
    end
    if #out == 0 then return "(empty) " .. path end
    return table.concat(out, "\n")
end

return M
)LUA";
const size_t kToolLsLuaLen = sizeof(kToolLsLua) - 1;

const char kToolCatLua[] = R"LUA(-- /runtime/tools/cat.lua
local M = { name = "cat", usage = "cat [-n] <path>" }

function M.run(rest, ctx)
    local numbered = false
    local path
    for _, a in ipairs(ctx.argv) do
        if a == "-n" then numbered = true
        elseif not path then path = a end
    end
    if not path then return "usage: " .. M.usage end

    local ok, text = pcall(rt.fs.read, path)
    if not ok then return "cat: " .. tostring(text) end
    if type(text) ~= "string" then return "cat: " .. path .. ": not a file" end
    if not numbered then return text end

    local out = {}
    local i = 0
    for line in (text .. "\n"):gmatch("(.-)\n") do
        i = i + 1
        out[#out + 1] = string.format("%4d  %s", i, line)
    end
    return table.concat(out, "\n")
end

return M
)LUA";
const size_t kToolCatLuaLen = sizeof(kToolCatLua) - 1;

const char kToolUpgradeLua[] = R"LUA(-- /runtime/tools/upgrade.lua —— 自定义升级（v2 里唯一能救命的流程）
--
--   upgrade status                 看暂存区/当前固件/待应用标记
--   upgrade fetch <url>            下载到 /sys/staging/app.bin（流式写入，不占 RAM）
--   upgrade apply                  写 ota_1 + 切 boot + 重启
--   upgrade apply --keep           写 ota_1 + 切 boot，但不重启
--   upgrade abort                  删暂存镜像
--   upgrade rollback               标记当前固件无效并回滚重启
--
-- 注：官方 OTA（self.upgrade_firmware）在 v2 里被 Kconfig 关掉，推官方固件会抹掉整个 app 分区。
local M = { name = "upgrade", usage = "upgrade status|fetch <url>|apply [--keep]|abort|rollback" }

local STAGING = "/sys/staging"
local IMAGE = STAGING .. "/app.bin"

local function human(n)
    if not n then return "?" end
    if n > 1024 * 1024 then return string.format("%.2f MB", n / 1048576) end
    if n > 1024 then return string.format("%.1f KB", n / 1024) end
    return tostring(n) .. " B"
end

local function image_size()
    local ok, st = pcall(rt.fs.stat, IMAGE)
    if ok and type(st) == "table" then return st.size end
    return nil
end

local function do_fetch(url, ctx)
    ctx.out("fetch " .. url .. " -> " .. IMAGE)
    if not net.download then
        return "error: net.download 未编译进固件（v2 需要流式下载绑定，不能整包进 RAM）"
    end
    local t0 = sys.millis and sys.millis() or 0
    local ok, res, err = pcall(net.download, url, IMAGE, 60000)
    if not ok then return "fetch failed: " .. tostring(res) end
    if not res then return "fetch failed: " .. tostring(err) end

    local size = type(res) == "table" and res.size or image_size()
    local dt = (sys.millis and sys.millis() or 0) - t0
    local speed = (dt > 0 and size) and string.format("%.1f KB/s", size / dt) or "?"
    ctx.out(string.format("ok: %s (%s)", human(size), speed))
    ctx.out("now run: upgrade apply")
    return 0
end

function M.run(rest, ctx)
    local sub = ctx.argv[1] or "status"
    local arg = ctx.argv[2]

    if sub == "status" then
        local pending = rt.pending and rt.pending() or false
        local size = image_size()
        ctx.out("staging : " .. (size and human(size) or "empty"))
        ctx.out("pending : " .. tostring(pending))
        ctx.out("firmware: " .. (rt.info and rt.info() or "?"))
        return 0
    end

    if sub == "fetch" then
        if not arg then return "usage: upgrade fetch <url>" end
        return do_fetch(arg, ctx)
    end

    if sub == "apply" then
        if not image_size() then return "error: 没有暂存镜像，先 upgrade fetch <url>" end
        local keep = false
        for _, a in ipairs(ctx.argv) do if a == "--keep" then keep = true end end
        ctx.out("applying " .. IMAGE .. " ...")
        local n, err = rt.ota_apply(IMAGE, not keep)
        if not n then return "apply failed: " .. tostring(err) end
        ctx.out(string.format("written %s, boot partition switched", human(n)))
        if not keep and sys.reboot then sys.reboot() end
        if not keep then ctx.out("(reboot requested)") end
        return 0
    end

    if sub == "abort" then
        if rt.fs.remove then pcall(rt.fs.remove, IMAGE) end
        ctx.out("staging cleared")
        return 0
    end

    if sub == "rollback" then
        if not rt.rollback then return "error: rt.rollback 缺失（需 esp_ota_mark_app_invalid_rollback_and_reboot 绑定）" end
        rt.rollback()
        return 0
    end

    return "usage: " .. M.usage
end

return M
)LUA";
const size_t kToolUpgradeLuaLen = sizeof(kToolUpgradeLua) - 1;

const char kToolDispLua[] = R"LUA(-- /runtime/tools/disp.lua —— 看屏幕事实（不再有布局/覆盖层）
--
-- 屏幕长什么样由小智原生 UI 决定；这个工具只负责把固件看到的屏幕事实摊出来，
-- 方便换屏、排障、或者给 Lua 屏驱模块（/runtime/display/panel_<w>x<h>.lua）取参数。
local M = { name = "disp", usage = "disp [panel|size]" }

local function panel()
    if not disp or not disp.panel then return nil, "disp.panel 未编译进固件" end
    local ok, p = pcall(disp.panel)
    if not ok then return nil, tostring(p) end
    if type(p) ~= "table" then return nil, "disp.panel 返回了非表" end
    return p
end

function M.run(rest, ctx)
    local sub = ctx.argv[1] or "show"
    local p, err = panel()
    if not p then return "disp: " .. tostring(err) end

    if sub == "size" then
        return string.format("%dx%d", p.w or 0, p.h or 0)
    end

    if sub == "panel" then
        local keys = {}
        for k in pairs(p) do keys[#keys + 1] = k end
        table.sort(keys)
        local out = {}
        for _, k in ipairs(keys) do out[#out + 1] = string.format("  %-8s %s", k, tostring(p[k])) end
        return "panel:\n" .. table.concat(out, "\n")
    end

    return string.format("panel %dx%d (%s) depth=%s color=%s touch=%s",
        p.w or 0, p.h or 0, tostring(p.name), tostring(p.depth), tostring(p.color), tostring(p.touch))
end

return M
)LUA";
const size_t kToolDispLuaLen = sizeof(kToolDispLua) - 1;

const char kToolMemLua[] = R"LUA(-- /runtime/tools/mem.lua —— 本地环回记忆（agent 自己写、自己读）
local M = { name = "mem", usage = "mem add <text> | tail [n] | clear | path" }
local FILE = "/data/mem/notes.jsonl"

local function ensure()
    if rt.fs.mkdir then pcall(rt.fs.mkdir, "/data/mem") end
end

function M.run(rest, ctx)
    local sub = ctx.argv[1] or "tail"
    if sub == "path" then return FILE end

    if sub == "add" then
        local body = rest:match("^%S+%s*(.*)$") or ""
        if body == "" then return "usage: mem add <text>" end
        ensure()
        local stamp = os.date("%Y-%m-%dT%H:%M:%S")
        local ok, err = pcall(rt.fs.append, FILE, stamp .. "\t" .. body:gsub("[\r\n]+", " ") .. "\n")
        if not ok then return "mem: " .. tostring(err) end
        return "noted"
    end

    if sub == "clear" then
        pcall(rt.fs.write, FILE, "")
        return "memory cleared"
    end

    local n = tonumber(ctx.argv[2]) or 10
    local ok, text = pcall(rt.fs.read, FILE)
    if not ok then return "(empty memory)" end
    local all = {}
    for line in (tostring(text) .. "\n"):gmatch("(.-)\n") do
        if line ~= "" then all[#all + 1] = line end
    end
    if #all == 0 then return "(empty memory)" end
    local from = math.max(1, #all - n + 1)
    local buf = {}
    for i = from, #all do buf[#buf + 1] = all[i] end
    return table.concat(buf, "\n")
end

return M
)LUA";
const size_t kToolMemLuaLen = sizeof(kToolMemLua) - 1;

const char kToolInstallLua[] = R"LUA(-- /runtime/tools/install.lua —— 把设备上的文件装进运行时（只能 user 级）
-- 系统级目标（/sys 提示词、/runtime/lib、/runtime/display 屏幕适配、shell.lua 本体）
-- 会被 C 层直接拒绝：那些能改 UI / 换内核的操作必须人手动做。
local M = {
    name = "install",
    usage = "install <src> <dst>   把 src 装到 /data 或 /runtime/{tools,skills,mods,shell,user,cache}",
}

function M.run(rest, ctx)
    local src, dst = ctx.argv[1], ctx.argv[2]
    if not dst then return "usage: " .. M.usage end
    local ok, res = pcall(sys.install_file, src, dst)
    if not ok then return "install: " .. tostring(res) end
    return string.format("installed %s (%d bytes)", dst, res)
end

return M
)LUA";
const size_t kToolInstallLuaLen = sizeof(kToolInstallLua) - 1;

const char kToolSndLua[] = R"LUA(-- /runtime/tools/snd.lua —— 放声音（走板子自己的 AudioCodec，不另起链路）
local M = { name = "snd", usage = "snd tone <hz> [ms] | snd vol [0..100] | snd play <file.wav> | snd info" }

function M.run(rest, ctx)
    local sub = ctx.argv[1] or "info"

    if not audio then return "audio 未编译进固件" end

    if sub == "info" then
        local ok, info = pcall(audio.info)
        if not ok then return "audio.info: " .. tostring(info) end
        return string.format("audio %dHz %dch vol=%d enabled=%s",
            info.rate, info.channels, info.volume, tostring(info.enabled))
    end

    if sub == "tone" then
        local hz = tonumber(ctx.argv[2]) or 440
        local ms = tonumber(ctx.argv[3]) or 200
        local ok, res = pcall(audio.tone, hz, ms)
        if not ok then return "snd tone: " .. tostring(res) end
        return string.format("tone %dHz %dms (%d 帧)", hz, ms, res)
    end

    if sub == "vol" then
        local v = tonumber(ctx.argv[2])
        local ok, res = pcall(audio.volume, v)
        if not ok then return "snd vol: " .. tostring(res) end
        return "volume = " .. tostring(res)
    end

    if sub == "play" then
        local path = ctx.argv[2]
        if not path then return "usage: snd play <file.wav>" end
        if not rt.fs.exists(path) then return "找不到 " .. path end
        local ok, res = pcall(audio.play, path)
        if not ok then return "snd play: " .. tostring(res) end
        return string.format("played %s (%d 帧)", path, res)
    end

    return "usage: " .. M.usage
end

return M
)LUA";
const size_t kToolSndLuaLen = sizeof(kToolSndLua) - 1;

const char kToolImgLua[] = R"LUA(-- /runtime/tools/img.lua —— 显示 RGB565 裸图（PC 侧转好，设备只搬像素）
-- 素材格式：裸 RGB565 小端，或带 8 字节头 "XZIM" + w(2) + h(2)
local M = { name = "img", usage = "img show <file> [w h] | img off | img info" }

function M.run(rest, ctx)
    local sub = ctx.argv[1] or "info"

    if sub == "info" then
        local ok, p = pcall(disp.panel)
        if not ok then return "disp.panel: " .. tostring(p) end
        local active = (ui and ui.active and ui.active()) and "已挂布局" or "无布局"
        return string.format("panel %dx%d (%s), canvas %s", p.w, p.h, tostring(p.name), active)
    end

    if sub == "off" then
        if ui and ui.finish then pcall(ui.finish) end
        return "canvas 已释放"
    end

    if sub == "show" then
        local path = ctx.argv[2]
        if not path then return "usage: img show <file> [w h]" end
        if not rt.fs.exists(path) then return "找不到 " .. path end
        local w = tonumber(ctx.argv[3])
        local h = tonumber(ctx.argv[4])
        if not w or not h then
            local ok, p = pcall(disp.panel)
            if not ok then return "取不到面板尺寸：" .. tostring(p) end
            w, h = p.w, p.h
        end
        if not ui.begin(w, h) then return string.format("ui.begin(%d,%d) 失败：这块屏不支持 canvas 接管", w, h) end
        local ok, res = pcall(ui.blit, path, w, h)
        if not ok then return "img show: " .. tostring(res) end
        if not res then return "img show: 贴图失败（尺寸或数据不对）" end
        ui.flush()
        return string.format("shown %s (%dx%d)", path, w, h)
    end

    return "usage: " .. M.usage
end

return M
)LUA";
const size_t kToolImgLuaLen = sizeof(kToolImgLua) - 1;

const char kToolSelftestLua[] = R"LUA(-- rt.mounted 在有些版本叫 rt.fs.mounted，这里做个薄适配，别让自检自己挂掉
local function mounted(p)
    local f = rt.mounted or (rt.fs and rt.fs.mounted)
    if not f then
        local okd = rt.fs and rt.fs.exists and rt.fs.exists(p)
        return okd and p or nil
    end
    local ok, v = pcall(f, p)
    if ok then return v end
    return nil
end
-- /runtime/tools/selftest.lua —— 上板自检：一次把底座过一遍，结果打到串口
-- 由 C 在首次启动时执行（CONFIG_AGENT_SELFTEST_ENABLE），之后可手动 `selftest` 再跑。
local out = {}
local function add(ok, name, detail)
    out[#out + 1] = string.format("[%s] %s%s", ok and "ok" or "FAIL", name,
        detail and (" :: " .. tostring(detail)) or "")
end

-- 1) 分区挂载
add(mounted("/runtime"), "/runtime mounted")
add(mounted("/sys"), "/sys mounted")
add(mounted("/data"), "/data mounted")

-- 2) 面板
local okp, panel = pcall(disp.panel)
add(okp, "disp.panel", okp and string.format("%dx%d %s", panel.w, panel.h, tostring(panel.name)) or panel)

-- 3) 运行时脚本能不能读
add(rt.fs.exists("/runtime/shell.lua"), "shell.lua seeded")
add(rt.fs.exists("/runtime/tools/ping.lua"), "ping.lua seeded")
add(rt.fs.exists("/runtime/tools/install.lua"), "install.lua seeded")

-- 4) sys.exec：执行一个小 chunk
local oke, r = pcall(sys.exec, "/runtime/tools/ping.lua")
add(oke, "sys.exec(ping.lua)", oke and type(r) or r)

-- 5) 屏幕：只验事实 + canvas 画一帧（不再有布局覆盖层）
if disp and disp.panel then
    local oks, sz = pcall(ui.size)
    add(oks, "ui.size", oks and string.format("%dx%d", sz.width, sz.height) or sz)
    local okc, r = pcall(function()
        ui.begin()
        ui.fill(0x0000)
        ui.rect(0, 0, 8, 8, 0xFFFF)
        ui.flush()
        ui.finish()
        return "canvas ok"
    end)
    add(okc, "ui.begin/fill/rect/flush/finish", okc and r or r)
else
    add(false, "disp.panel", "no display bindings")
end

-- 6) 声音：一声短哔
if audio then
    local oks, frames = pcall(audio.tone, 880, 120)
    add(oks, "audio.tone(880,120)", oks and frames or frames)
    local _, info = pcall(audio.info)
    if info then add(true, "audio.info", string.format("%dHz %dch vol=%d", info.rate, info.channels, info.volume)) end
else
    add(false, "audio.*", "no audio bindings")
end

-- 7) 环回记忆
local memfn = (rt and rt.mem_add) or _G.__agent_mem_note or function() return "no mem binding" end
local okm, mres = pcall(memfn, "selftest ran")
add(okm, "mem", mres)

return table.concat(out, "\n")
)LUA";
const size_t kToolSelftestLuaLen = sizeof(kToolSelftestLua) - 1;

const char kToolGpioLua[] = R"LUA(-- /runtime/tools/gpio.lua  v1
-- GPIO / ADC 命令行入口。能力来自 C 侧的 gpio 库：
--   gpio.mode(pin, "out"|"in"|"in_pullup") / gpio.write(pin, 0|1)
--   gpio.read(pin) / gpio.toggle(pin) / gpio.pulse(pin, us) / gpio.scan() / gpio.adc(ch)
local M = { name = "gpio", usage = "gpio scan | read <pin> | high <pin> | low <pin> | toggle <pin> | pulse <pin> [us] | adc <ch> | blink <pin> [n]" }

local function pin_of(s)
    local n = tonumber(s)
    if not n then return nil end
    if n < 0 or n > 48 then return nil end
    return math.floor(n)
end

local function scan()
    local ok, res = pcall(gpio.scan)
    if not ok or type(res) ~= "table" or type(res.levels) ~= "table" then
        return "gpio.scan failed: " .. tostring(res)
    end
    local pins = {}
    for k, _ in pairs(res.levels) do pins[#pins + 1] = tonumber(k) end
    table.sort(pins)
    local out = { string.format("gpio scan: %d readable pins (level)", #pins) }
    local line = {}
    for i, p in ipairs(pins) do
        line[#line + 1] = string.format("%d=%d", p, res.levels[tostring(p)])
        if #line >= 6 then
            out[#out + 1] = "  " .. table.concat(line, "  ")
            line = {}
        end
    end
    if #line > 0 then out[#out + 1] = "  " .. table.concat(line, "  ") end
    return table.concat(out, "\n")
end

function M.run(rest, ctx)
    local a = ctx.argv or {}
    local sub = a[1]
    if not sub then return "usage: " .. M.usage end

    if sub == "scan" then return scan() end

    if sub == "adc" then
        local ch = tonumber(a[2])
        if not ch then return "usage: gpio adc <channel>  (0-9 = ADC1, 10-17 -> unit2 传 8+)" end
        local ok, v = pcall(gpio.adc, math.floor(ch))
        if not ok then return "adc failed: " .. tostring(v) end
        return string.format("adc ch%d raw=%d", math.floor(ch), v)
    end

    local pin = pin_of(a[2])
    if not pin then return "usage: " .. M.usage end

    if sub == "read" then
        local ok, v = pcall(gpio.read, pin)
        if not ok then return "read failed: " .. tostring(v) end
        return string.format("gpio %d level=%d", pin, v)
    end

    if sub == "high" or sub == "low" or sub == "toggle" or sub == "pulse" or sub == "blink" then
        gpio.mode(pin, "out")
    end

    if sub == "high" then
        gpio.write(pin, 1)
        return string.format("gpio %d -> HIGH", pin)
    elseif sub == "low" then
        gpio.write(pin, 0)
        return string.format("gpio %d -> LOW", pin)
    elseif sub == "toggle" then
        local ok, v = pcall(gpio.toggle, pin)
        if not ok then return "toggle failed: " .. tostring(v) end
        return string.format("gpio %d -> %s", pin, v == 1 and "HIGH" or "LOW")
    elseif sub == "pulse" then
        local us = tonumber(a[3]) or 20000
        gpio.pulse(pin, math.floor(us))
        return string.format("gpio %d pulse %dus", pin, math.floor(us))
    elseif sub == "blink" then
        local n = tonumber(a[3]) or 3
        if n > 20 then n = 20 end
        for i = 1, n do
            gpio.write(pin, 1)
            if sys.delay then sys.delay(200) end
            gpio.write(pin, 0)
            if sys.delay then sys.delay(200) end
        end
        return string.format("gpio %d blink x%d done", pin, n)
    end

    return "usage: " .. M.usage
end

return M
)LUA";
const size_t kToolGpioLuaLen = sizeof(kToolGpioLua) - 1;

const char kToolLibsLua[] = R"LUA(-- /runtime/tools/libs.lua  v1
-- 标准库体检：逐个跑一小段真实调用，而不是只看 require 成不成功。
local M = { name = "libs", usage = "libs [name]" }

local checks = {}
local function check(name, fn)
    checks[#checks + 1] = { name = name, fn = fn }
end

check("base", function()
    local ok = select("#", 1, 2, 3) == 3 and rawget(_G, "_G") ~= nil
    local ok2 = type(pcall(error, "x")) == "boolean" and tostring(123) == "123"
    return ok and ok2, "select/rawget/pcall/tostring"
end)
check("string", function()
    local s = string.format("%s-%d-%.2f", "a", 7, 1.5)
    local g = string.gsub("abcabc", "b", "B")
    return s == "a-7-1.50" and g == "aBcaBc", s .. " " .. g
end)
check("string.pack", function()
    local ok, packed = pcall(string.pack, "<i4I2", 1, 2)
    local back = ok and { string.unpack("<i4I2", packed) } or {}
    return ok and back[1] == 1 and back[2] == 2, "pack/unpack"
end)
check("table", function()
    local t = { 3, 1, 2 }
    table.sort(t)
    table.insert(t, 4)
    return table.concat(t, ",") == "1,2,3,4", table.concat(t, ",")
end)
check("math", function()
    local ok = math.max(1, 2) == 2 and math.floor(1.9) == 1 and math.tointeger(3.0) == 3
    return ok and math.maxinteger > 0, "maxinteger=" .. tostring(math.maxinteger)
end)
check("coroutine", function()
    local co = coroutine.create(function(a)
        local b = coroutine.yield(a + 1)
        return b * 2
    end)
    local ok1, v1 = coroutine.resume(co, 10)
    local ok2, v2 = coroutine.resume(co, 5)
    return ok1 and v1 == 11 and ok2 and v2 == 10, "yield/return " .. tostring(v1) .. "/" .. tostring(v2)
end)
check("utf8", function()
    local s = "\u{4e2d}\u{6587}"
    return utf8.len(s) == 2 and utf8.codepoint("\u{4e2d}") == 0x4e2d, "len=" .. tostring(utf8.len(s))
end)
check("io", function()
    local path = "/data/.libcheck.tmp"
    local f = io.open(path, "w")
    if not f then return false, "open(w) failed" end
    f:write("ok")
    f:close()
    local r = io.open(path, "r")
    local body = r and r:read("*a") or nil
    if r then r:close() end
    os.remove(path)
    return body == "ok", "write/read " .. tostring(body)
end)
check("os", function()
    local t = os.date("%Y")
    local d = os.time()
    local el = os.clock()
    return t ~= nil and d > 0 and el >= 0, "date=" .. tostring(t)
end)
check("package", function()
    return type(package.path) == "string" and package.path:find("/runtime/lib", 1, true) ~= nil,
        package.path
end)
check("debug", function()
    local ok, info = pcall(debug.getinfo, 1, "S")
    return ok and type(info) == "table", ok and info.short_src or "?"
end)

-- ---- 扩展库（原生 C + 纯 Lua 移植层）----
check("lpeg", function()
    local lpeg = require("lpeg")
    local m = lpeg.match(lpeg.C(lpeg.R("az") ^ 1), "abc123")
    return m == "abc", tostring(m)
end)
check("zlib", function()
    local zlib = require("zlib")
    local packed = zlib.compress("hello hello hello hello")
    local back = zlib.uncompress(packed)
    local crc = zlib.crc32("123456789")
    return back == "hello hello hello hello" and crc == 0xCBF43926,
        string.format("%d->%d crc=%08x", 23, #packed, crc)
end)
check("json", function()
    local j = require("json")
    local s = j.encode({ a = 1 })
    local t = j.decode(s)
    return type(s) == "string" and type(t) == "table" and t.a == 1, s
end)
check("dkjson", function()
    local dk = require("dkjson")
    local s = dk.encode({ 1, 2, 3 })
    local v = dk.decode(s)
    return s == "[1,2,3]" and v[3] == 3, s
end)
check("struct", function()
    local struct = require("struct")
    local packed, nextpos = struct.pack(">I2", 0x1234)
    local a, b = struct.unpack(">I2", packed)
    return a == 0x1234 and nextpos == 3 and b == 3, string.format("%02x/%d", string.byte(packed), nextpos)
end)
check("lfs", function()
    local lfs = require("lfs")
    local a = lfs.attributes("/data")
    local n = 0
    for _ in lfs.dir("/data") do n = n + 1 end
    return a ~= nil and a.mode == "directory" and n >= 2, "mode=" .. tostring(a and a.mode) .. " entries=" .. n
end)
check("socket", function()
    local socket = require("socket")
    local url = require("socket.url")
    local http = require("socket.http")
    local ltn12 = require("socket.ltn12")
    local u = url.parse("https://example.com:8443/a?b=1")
    return type(socket.gettime()) == "number" and u.host == "example.com" and u.port == "8443"
        and type(http.request) == "function" and type(ltn12.pump) == "table",
        (u.scheme or "?") .. "://" .. tostring(u.host) .. ":" .. tostring(u.port)
end)
check("ssl", function()
    local ssl = require("ssl")
    return type(ssl.https) == "table" and type(ssl.https.request) == "function", ssl._VERSION
end)
check("re", function()
    local re = require("re")
    -- 注意两点：re.match(subject, pattern) 无捕获时返回结束位置，取子串用 re.find；re 语法里不要用 ^ 锚点
    local i, e = re.find("abc123", "[a-z]+")
    return i == 1 and e == 3, tostring(i) .. "," .. tostring(e)
end)

function M.run(rest, ctx)
    local only = (ctx.argv and ctx.argv[1]) or nil
    local lines, bad = {}, 0
    for _, c in ipairs(checks) do
        if not only or c.name == only then
            -- 开机自检会走这里：打印一行，卡住时串口上最后一行就是凶手
            if print then print("[libcheck] " .. tostring(c.name)) end
            local ok, res, detail = pcall(c.fn)
            local pass = ok and res
            if not pass then bad = bad + 1 end
            lines[#lines + 1] = string.format("  %-12s %s  %s", c.name, pass and "OK  " or "FAIL",
                tostring(detail or (ok and "" or res)))
        end
    end
    if #lines == 0 then return "unknown lib: " .. tostring(only) end
    table.insert(lines, 1, "lua stdlib check (" .. tostring(_VERSION) .. ")")
    lines[#lines + 1] = string.format("--- %d fail", bad)
    return table.concat(lines, "\n")
end

return M
)LUA";
const size_t kToolLibsLuaLen = sizeof(kToolLibsLua) - 1;

const char kToolPcmcpLua[] = R"LUA(-- /runtime/tools/pcmcp.lua  v1
-- 小智 -> PC（xiaozhi-pc-mcp）的入口。填一次地址+密钥，之后直接调工具。
--   pcmcp set <http://ip:7799/mcp> <key>
--   pcmcp show
--   pcmcp health
--   pcmcp tools
--   pcmcp call <tool> [json参数]
local M = { name = "pcmcp", usage = "pcmcp set <url> <key> | show | health | tools | call <tool> [json]" }

local function lib()
    local ok, mod = pcall(require, "pcmcp")
    if not ok then return nil, tostring(mod) end
    return mod
end

function M.run(rest, ctx)
    local a = ctx.argv or {}
    local sub = a[1] or "show"
    local pc, err = lib()
    if not pc then return "启动 pcmcp 库失败: " .. tostring(err) end

    if sub == "set" then
        local url, key = a[2], a[3]
        if not url then return "usage: " .. M.usage end
        if not url:match("^https?://") then url = "http://" .. url end
        if not url:match("/mcp$") then url = url .. "/mcp" end
        local ok, e = pc.save(url, key or "")
        if not ok then return "保存失败: " .. tostring(e) end
        return string.format("已保存: %s%s", url, (key and key ~= "") and "（含密钥签名）" or "（无密钥）")
    end

    if sub == "show" then
        local c = pc.config()
        return string.format("url=%s\nkey=%s", tostring(c.url), (c.key and c.key ~= "") and "已设置(签名)" or "未设置")
    end

    if sub == "health" then
        local res, e = pc.health()
        if not res then return "health 失败: " .. tostring(e) end
        return string.format("ok=%s server=%s tools=%d readonly=%s",
            tostring(res.ok), tostring(res.server), #(res.tools or {}), tostring(res.readonly))
    end

    if sub == "tools" then
        local tools, e = pc.list()
        if not tools then return "取工具列表失败: " .. tostring(e) end
        local names = {}
        for _, t in ipairs(tools) do names[#names + 1] = t.name end
        return string.format("%d 个工具: %s", #names, table.concat(names, ", "))
    end

    if sub == "call" then
        local tool = a[2]
        if not tool then return "usage: pcmcp call <tool> [json]" end
        local args = {}
        if a[3] then
            local okj, decoded = pcall(json.decode, table.concat(a, " ", 3))
            if okj and type(decoded) == "table" then args = decoded end
        end
        local res, e = pc.call(tool, args)
        if not res then return "调用失败: " .. tostring(e) end
        if type(res) == "table" and res.content then
            local parts = {}
            for _, c in ipairs(res.content) do
                if c.text then parts[#parts + 1] = c.text end
            end
            if #parts > 0 then return table.concat(parts, "\n") end
        end
        local okj, text = pcall(json.encode, res)
        return okj and text or tostring(res)
    end

    return "usage: " .. M.usage
end

return M
)LUA";
const size_t kToolPcmcpLuaLen = sizeof(kToolPcmcpLua) - 1;

const char kLibSha256Lua[] = R"LUA(-- /runtime/lib/sha256.lua —— 纯 Lua 5.4 的 SHA-256 / HMAC-SHA256
--
-- 为什么要自己写：设备上没有 OpenSSL，也没有 LuaSec。签名只对几百字节的
-- JSON-RPC 请求体做一次，纯 Lua 完全够用（1KB 大约几十毫秒），换来的是
-- "密钥永不上线"——只把算出来的哈希发出去。
local M = {}

-- 注意：SHA-256 里大量三参异或（S1 = e>>>6 ^ e>>>11 ^ e>>>25），
-- 必须写成变参，否则 Lua 会静默丢掉第三个参数，哈希就全错了。
local function bxor(...)
    local r = 0
    for i = 1, select("#", ...) do
        r = r ~ (select(i, ...))
    end
    return r & 0xffffffff
end
local band = function(a, b) return a & b end
local bor = function(a, b) return a | b end
local bnot = function(a) return (~a) & 0xffffffff end
local shr = function(a, n) return (a >> n) & 0xffffffff end
local shl = function(a, n) return (a << n) & 0xffffffff end
local rotr = function(a, n) return bor(shr(a, n), shl(a, 32 - n)) end
local add = function(a, b) return (a + b) & 0xffffffff end

local K = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
}

local function to_bytes(s)
    local t = { string.byte(s, 1, #s) }
    return t, #s
end

local function pack_block(bytes, i)
    local w = {}
    for j = 0, 15 do
        local a, b, c, d = bytes[i + j * 4], bytes[i + j * 4 + 1], bytes[i + j * 4 + 2], bytes[i + j * 4 + 3]
        w[j + 1] = (a << 24 | b << 16 | c << 8 | d) & 0xffffffff
    end
    for j = 17, 64 do
        local s0 = bxor(rotr(w[j - 15], 7), rotr(w[j - 15], 18), shr(w[j - 15], 3))
        local s1 = bxor(rotr(w[j - 2], 17), rotr(w[j - 2], 19), shr(w[j - 2], 10))
        w[j] = add(add(add(w[j - 16], s0), w[j - 7]), s1)
    end
    return w
end

function M.sha256(msg)
    local bytes, len = to_bytes(msg)
    local bitlen = len * 8
    bytes[len + 1] = 0x80
    for i = len + 2, ((len + 8) // 64 + 1) * 64 do
        bytes[i] = 0
    end
    local total = ((len + 8) // 64 + 1) * 64
    -- 长度字段（大端 64 位）：本实现只处理 < 512MB 的输入，高 32 位恒 0
    bytes[total - 3] = (bitlen >> 24) & 0xff
    bytes[total - 2] = (bitlen >> 16) & 0xff
    bytes[total - 1] = (bitlen >> 8) & 0xff
    bytes[total] = bitlen & 0xff

    local h0, h1, h2, h3 = 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a
    local h4, h5, h6, h7 = 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19

    for i = 1, total, 64 do
        local w = pack_block(bytes, i)
        local a, b, c, d, e, f, g, h = h0, h1, h2, h3, h4, h5, h6, h7
        for j = 1, 64 do
            local S1 = bxor(rotr(e, 6), rotr(e, 11), rotr(e, 25))
            local ch = bxor(band(e, f), band(bnot(e), g))
            local t1 = add(add(add(add(h, S1), ch), K[j]), w[j])
            local S0 = bxor(rotr(a, 2), rotr(a, 13), rotr(a, 22))
            local maj = bxor(band(a, b), band(a, c), band(b, c))
            local t2 = add(S0, maj)
            h, g, f, e, d, c, b, a = g, f, e, add(d, t1), c, b, a, add(t1, t2)
        end
        h0 = add(h0, a); h1 = add(h1, b); h2 = add(h2, c); h3 = add(h3, d)
        h4 = add(h4, e); h5 = add(h5, f); h6 = add(h6, g); h7 = add(h7, h)
    end

    return string.format("%08x%08x%08x%08x%08x%08x%08x%08x", h0, h1, h2, h3, h4, h5, h6, h7)
end

function M.hmac_sha256(key, msg)
    local block = 64
    if #key > block then key = M.sha256(key) end
    key = key .. string.rep("\0", block - #key)
    local ipad, opad = {}, {}
    for i = 1, block do
        local b = key:byte(i)
        ipad[i] = string.char(bxor(b, 0x36))
        opad[i] = string.char(bxor(b, 0x5c))
    end
    local inner = M.sha256(table.concat(ipad) .. msg)
    -- inner 是 hex，需要还原成字节再喂给外层
    local raw = inner:gsub("%x%x", function(cc) return string.char(tonumber(cc, 16)) end)
    return M.sha256(table.concat(opad) .. raw)
end

return M
)LUA";
const size_t kLibSha256LuaLen = sizeof(kLibSha256Lua) - 1;

const char kLibPcmcpLua[] = R"LUA(-- /runtime/lib/pcmcp.lua —— 带签名的小智 -> PC MCP 客户端
--
-- 配置放在 /data/pc.mcp（一行 URL、一行 KEY）：
--   url=http://192.168.1.10:7799/mcp
--   key=<部署时打印的那串>
--
-- 关键点：key 只参与 HMAC-SHA256 计算，发出去的是签名（hex），
-- 抓包只能看到哈希，看不到密钥；服务端用同一把 key 验签。
local sha = require("sha256")

local M = { cfg_path = "/data/pc.mcp" }

local function read_config()
    local f = io.open(M.cfg_path, "r")
    if not f then return {} end
    local t = {}
    for line in f:read("*a"):gmatch("[^\r\n]+") do
        local k, v = line:match("^%s*([%w_]+)%s*=%s*(.-)%s*$")
        if k then t[k] = v end
    end
    f:close()
    return t
end

function M.config()
    local c = read_config()
    M.url = c.url
    M.key = c.key
    return c
end

function M.save(url, key)
    local f = io.open(M.cfg_path, "w")
    if not f then return nil, "写不了 " .. M.cfg_path end
    f:write("url=", url, "\nkey=", key or "", "\n")
    f:close()
    M.url, M.key = url, key
    return true
end

local function nonce()
    -- 没有随机源也能用：时钟 + 计数器 + 栈地址味道的 table 地址，足够了
    M.seq = (M.seq or 0) + 1
    return string.format("%x%x%x", os.time(), M.seq, math.floor((os.clock() * 1000) % 65536))
end

-- 原始 JSON-RPC：body 是已经序列化好的字符串（签名要签原始字节）
function M.post(body, opts)
    opts = opts or {}
    local url, key = M.url, M.key
    if not url or url == "" then
        local c = M.config()
        url, key = c.url, c.key
    end
    if not url or url == "" then return nil, "没有配置 MCP 地址（pcmcp set <url> <key>）" end

    local headers = { ["Content-Type"] = "application/json" }
    if key and key ~= "" then
        local ts = os.time()
        local n = nonce()
        headers["X-XZ-Ts"] = tostring(ts)
        headers["X-XZ-Nonce"] = n
        headers["X-XZ-Sign"] = sha.hmac_sha256(key, tostring(ts) .. "." .. n .. "." .. body)
    end

    local ok, res = pcall(net.http, "POST", url, body, headers, opts.timeout or 12000)
    if not ok then return nil, tostring(res) end
    if type(res) ~= "table" then return nil, "空响应" end
    if not res.status or res.status >= 400 then
        return nil, string.format("HTTP %s %s", tostring(res.status), tostring(res.body or ""))
    end
    local okj, decoded = pcall(json.decode, res.body or "")
    if not okj then return nil, "响应不是 JSON: " .. tostring(res.body) end
    return decoded
end

-- MCP 高层调用：自动 initialize，再 tools/call
function M.call(tool, args, opts)
    opts = opts or {}
    local id = (M.next_id or 0) + 1
    M.next_id = id
    local payload = {
        jsonrpc = "2.0",
        id = id,
        method = "tools/call",
        params = { name = tool, arguments = args or {} },
    }
    local body = json.encode(payload)
    local res, err = M.post(body, opts)
    if not res then return nil, err end
    if res.error then return nil, tostring(res.error.message or "rpc error") end
    return res.result
end

function M.list(opts)
    local id = (M.next_id or 0) + 1
    M.next_id = id
    local res, err = M.post(json.encode({ jsonrpc = "2.0", id = id, method = "tools/list" }), opts)
    if not res then return nil, err end
    return res.result and res.result.tools or {}
end

function M.health()
    local url = M.url
    if not url or url == "" then url = M.config().url end
    if not url or url == "" then return nil, "没有配置地址" end
    local base = url:gsub("/mcp$", "")
    local ok, res = pcall(net.http, "GET", base .. "/healthz", nil, nil, 5000)
    if not ok or type(res) ~= "table" then return nil, tostring(res) end
    local okj, decoded = pcall(json.decode, res.body or "")
    if not okj then return nil, tostring(res.body) end
    return decoded
end

return M
)LUA";
const size_t kLibPcmcpLuaLen = sizeof(kLibPcmcpLua) - 1;

const char kLibCoreutilsLua[] = R"LUA(-- /runtime/lib/coreutils.lua —— 单用户 busybox 的"命令实现体"
--
-- 为什么集中在一个文件：设备 SPIFFS 文件数多一个就多一点开销，而每个命令的实现
-- 都只有几十行。这里放实现，/runtime/tools/<name>.lua 只做 4 行转发，
-- 于是"删掉一个文件 = 删掉一条命令"依然成立，改实现也只需要动这一处。
--
-- 约定：所有命令都按 shell 的工具契约来
--   C.run("cp", rest, ctx)   ctx.argv 已切好   ctx.out 输出
-- 返回 string / number(退出码)，和别的工具一致。
local M = {}

-- ---------------------------------------------------------------- 基础工具

local FS = nil
local function fs()
    if FS then return FS end
    FS = (rt and rt.fs) or nil
    return FS
end

function M.split(s)
    local t = {}
    for w in tostring(s or ""):gmatch("%S+") do t[#t + 1] = w end
    return t
end

local function read(path)
    local f = fs()
    if not f then return nil, "no rt.fs" end
    local ok, data = pcall(f.read, path)
    if not ok then return nil, tostring(data) end
    return data
end

local function write(path, data)
    local f = fs()
    if not f then return nil, "no rt.fs" end
    local ok, res = pcall(f.write, path, data)
    if not ok then return nil, tostring(res) end
    return true
end

local function append(path, data)
    local f = fs()
    if not f then return nil, "no rt.fs" end
    local ok, res = pcall(f.append, path, data)
    if not ok then return nil, tostring(res) end
    return true
end

local function stat(path)
    local f = fs()
    if not f or not f.stat then return nil end
    local ok, st = pcall(f.stat, path)
    if not ok or type(st) ~= "table" then return nil end
    return st
end

local function is_dir(path)
    local st = stat(path)
    return st ~= nil and st.type == "dir"
end

local function exists(path)
    return stat(path) ~= nil
end

local function list(path)
    local f = fs()
    if not f then return {} end
    local ok, items = pcall(f.list, path)
    if not ok or type(items) ~= "table" then return {} end
    return items
end

local function basename(path)
    return (tostring(path):gsub("/+$", ""):match("([^/]+)$")) or path
end

local function dirname(path)
    local d = tostring(path):match("^(.*)/[^/]*$")
    if not d or d == "" then return "/" end
    return d
end

local function join(a, b)
    if a:sub(-1) == "/" then return a .. b end
    return a .. "/" .. b
end

function M.human(n)
    n = tonumber(n) or 0
    if n < 1024 then return string.format("%dB", n) end
    if n < 1024 * 1024 then return string.format("%.1fK", n / 1024) end
    return string.format("%.1fM", n / 1024 / 1024)
end

local function text_lines(text)
    local t = {}
    for line in (tostring(text) .. "\n"):gmatch("(.-)\n") do
        t[#t + 1] = line:gsub("\r$", "")
    end
    -- 末尾因为补了一个 \n，会多出一个空串；文本本身以 \n 结尾时要去掉
    if #t > 0 and t[#t] == "" then t[#t] = nil end
    return t
end

-- 逐层遍历；cb(path, item) 返回 false 可停止向下
local function walk(path, cb, depth, max_depth)
    depth = depth or 0
    if max_depth and depth > max_depth then return end
    for _, it in ipairs(list(path)) do
        local name = (type(it) == "table") and it.name or tostring(it)
        local kind = (type(it) == "table") and (it.type or "file") or "file"
        local full = join(path, name)
        local size = (type(it) == "table") and (it.size or 0) or 0
        if cb(full, name, kind, size) ~= false and kind == "dir" then
            walk(full, cb, depth + 1, max_depth)
        end
    end
end
M.walk = walk

-- 简易通配：* ? 转 Lua pattern
local function glob_to_pattern(p)
    local s = p:gsub("[%.%-%+%[%]%(%)%$%^%%]", "%%%0")
    s = s:gsub("%*", ".*"):gsub("%?", ".")
    return "^" .. s .. "$"
end

-- 参数解析：返回 opts 表 + 位置参数表。spec 里写允许的短选项，如 "-nrc"
local function parse(argv, spec)
    local opts, args = {}, {}
    local i = 1
    while i <= #argv do
        local a = argv[i]
        if a == "--" then
            i = i + 1
            while i <= #argv do args[#args + 1] = argv[i]; i = i + 1 end
            break
        elseif a:sub(1, 2) == "--" then
            opts[a:sub(3)] = true
        elseif a:sub(1, 1) == "-" and #a > 1 then
            local unknown
            for c in a:sub(2):gmatch(".") do
                if spec and spec:find(c, 1, true) then
                    opts[c] = true
                else
                    unknown = c
                end
            end
            if unknown then opts.bad = "-" .. unknown end
        else
            args[#args + 1] = a
        end
        i = i + 1
    end
    return opts, args
end

-- 带值选项：返回 opts 值表 + 位置参数（支持 -n 5 与 -n5）
local function parse_val(argv, valspec, spec)
    local opts, args = {}, {}
    local i = 1
    while i <= #argv do
        local a = argv[i]
        if a == "--" then
            i = i + 1
            while i <= #argv do args[#args + 1] = argv[i]; i = i + 1 end
            break
        elseif a:sub(1, 2) == "--" then
            opts[a:sub(3)] = true
        elseif a:sub(1, 1) == "-" and #a > 1 then
            local c = a:sub(2, 2)
            if valspec:find(c, 1, true) then
                local v = a:sub(3)
                if v == "" then
                    i = i + 1
                    v = argv[i]
                end
                opts[c] = v
            else
                for ch in a:sub(2):gmatch(".") do opts[ch] = true end
            end
        else
            args[#args + 1] = a
        end
        i = i + 1
    end
    return opts, args
end

local function each_input(args, fn)
    -- 没有文件参数时读 /dev/null 式的空输入：设备没有 stdin，直接报用法
    if #args == 0 then return nil, "缺少文件参数（设备没有 stdin，请显式给路径）" end
    local ok_all = true
    for _, path in ipairs(args) do
        local data, err = read(path)
        if not data then
            ok_all = false
            fn(nil, path, err)
        else
            fn(data, path)
        end
    end
    return ok_all
end

-- ---------------------------------------------------------------- 命令实现

local C = {}

-- 用法表：wrapper 拿它填 usage，help 也用得到
local USAGE = {
    echo = "echo [-n] <text...> [> path | >> path]",
    cp = "cp [-r] <src> <dst>",
    mv = "mv <src> <dst>",
    rm = "rm [-r] <path...>",
    mkdir = "mkdir [-p] <path...>",
    touch = "touch <path...>",
    stat = "stat <path>",
    head = "head [-n N] <path>",
    tail = "tail [-n N | -c N] <path>",
    wc = "wc [-l] [-w] [-c] <path...>",
    grep = "grep [-i] [-n] [-v] [-c] [-E] <pattern> <path...>",
    sort = "sort [-r] [-n] [-u] <path>",
    uniq = "uniq [-c] <path>",
    cut = "cut [-d delim] [-f 1,3] <path>",
    df = "df",
    du = "du [-s] [path]",
    date = "date [+format]",
    uptime = "uptime",
    sleep = "sleep <seconds>",
    hexdump = "hexdump [-C] <path> [offset] [len]",
    base64 = "base64 [-d] <path | -s text> [-o out]",
    sha256sum = "sha256sum <path...> | sha256sum -s <text>",
    wget = "wget <url> [-o path]",
    curl = "curl [-X method] [-d body] [-o path] <url>",
    which = "which <cmd>",
    tree = "tree [path] [depth]",
    find = "find [path] [pattern]",
    uname = "uname",
    newtool = "newtool <name> [usage...]    生成一个工具骨架到 /runtime/tools/",
    sh = "sh <file.lsh> | sh -e \"cmd; cmd\"",
}

function M.usage(name)
    return USAGE[name] or (name .. " [?]")
end

function C.echo(rest, ctx)
    local opts, args = parse(ctx.argv, "nE")
    local text, target, mode = {}, nil, "w"
    local i = 1
    while i <= #args do
        local a = args[i]
        if a == ">" or a == ">>" then
            target = args[i + 1]
            mode = (a == ">>") and "a" or "w"
            i = i + 2
        else
            text[#text + 1] = a
            i = i + 1
        end
    end
    local body = table.concat(text, " ")
    if not opts.n then body = body .. "\n" end
    if target then
        if not target:match("^/") then target = "/data/" .. target end
        local ok, err = (mode == "a") and append(target, body) or write(target, body)
        if not ok then return "echo: " .. tostring(err) end
        return ""
    end
    return body:gsub("\n$", "")
end

local function copy_into(src, dst)
    local data, err = read(src)
    if not data then return nil, err end
    local ok, werr = write(dst, data)
    if not ok then return nil, werr end
    return true
end

function C.cp(rest, ctx)
    local opts, args = parse(ctx.argv, "rv")
    if #args < 2 then return "usage: " .. M.usage("cp") end
    local dst = args[#args]
    local n = 0
    for i = 1, #args - 1 do
        local src = args[i]
        local target = dst
        if is_dir(dst) then target = join(dst, basename(src)) end
        if is_dir(src) then
            if not opts.r then return "cp: " .. src .. " is a directory (use -r)" end
            local queue = { { src, target } }
            while #queue > 0 do
                local pair = table.remove(queue, 1)
                local ok, err = (fs().mkdir)(pair[2])
                if not ok then return "cp: " .. tostring(err) end
                for _, it in ipairs(list(pair[1])) do
                    local name = (type(it) == "table") and it.name or tostring(it)
                    local kind = (type(it) == "table") and (it.type or "file") or "file"
                    local s2, d2 = join(pair[1], name), join(pair[2], name)
                    if kind == "dir" then
                        queue[#queue + 1] = { s2, d2 }
                    else
                        local ok2, err2 = copy_into(s2, d2)
                        if not ok2 then return "cp: " .. tostring(err2) end
                        n = n + 1
                    end
                end
            end
        else
            local ok, err = copy_into(src, target)
            if not ok then return "cp: " .. tostring(err) end
            n = n + 1
        end
    end
    if opts.v then return string.format("copied %d file(s) -> %s", n, dst) end
    return ""
end

function C.mv(rest, ctx)
    local opts, args = parse(ctx.argv, "v")
    if #args ~= 2 then return "usage: " .. M.usage("mv") end
    local src, dst = args[1], args[2]
    if is_dir(dst) then dst = join(dst, basename(src)) end
    local ok, err = copy_into(src, dst)
    if not ok then
        -- 目录用 copy+删 的方式搬
        if is_dir(src) then
            local rc = C.cp(src .. " " .. dst .. " -r", { argv = { "-r", src, dst }, out = ctx.out })
            if type(rc) == "string" and rc ~= "" then return rc end
        else
            return "mv: " .. tostring(err)
        end
    end
    local rok = pcall(fs().remove, src)
    if not rok then
        -- 目录需要递归删
        local rc = C.rm(src .. " -r", { argv = { "-r", src }, out = ctx.out })
        if type(rc) == "string" and rc ~= "" then return rc end
    end
    if opts.v then return string.format("moved %s -> %s", src, dst) end
    return ""
end

function C.rm(rest, ctx)
    local opts, args = parse(ctx.argv, "rfv")
    if #args == 0 then return "usage: " .. M.usage("rm") end
    local n = 0
    local function rm_one(path)
        if is_dir(path) then
            if not opts.r then return "rm: " .. path .. " is a directory (use -r)" end
            for _, it in ipairs(list(path)) do
                local name = (type(it) == "table") and it.name or tostring(it)
                local err = rm_one(join(path, name))
                if err then return err end
            end
            local ok, err = pcall(fs().remove, path)
            if not ok then return "rm: " .. tostring(err) end
        else
            local ok, err = pcall(fs().remove, path)
            if not ok then return "rm: " .. tostring(err) end
        end
        n = n + 1
        return nil
    end
    for _, path in ipairs(args) do
        local err = rm_one(path)
        if err then return err end
    end
    if opts.v then return string.format("removed %d", n) end
    return ""
end

function C.mkdir(rest, ctx)
    local opts, args = parse(ctx.argv, "pv")
    if #args == 0 then return "usage: " .. M.usage("mkdir") end
    for _, path in ipairs(args) do
        local parts, cur = {}, ""
        for seg in path:gmatch("[^/]+") do
            parts[#parts + 1] = seg
        end
        for i, seg in ipairs(parts) do
            cur = cur .. "/" .. seg
            if not is_dir(cur) then
                local ok, err = pcall(fs().mkdir, cur)
                if not ok then return "mkdir: " .. tostring(err) end
            end
            if not opts.p and i < #parts then
                -- 没有 -p 时也允许逐级建（设备上几乎不会踩权限问题），保持好用优先
            end
        end
    end
    if opts.v then return "created " .. table.concat(args, " ") end
    return ""
end

function C.touch(rest, ctx)
    local _, args = parse(ctx.argv, "")
    if #args == 0 then return "usage: " .. M.usage("touch") end
    for _, path in ipairs(args) do
        if not exists(path) then
            local ok, err = write(path, "")
            if not ok then return "touch: " .. tostring(err) end
        end
    end
    return ""
end

function C.stat(rest, ctx)
    local _, args = parse(ctx.argv, "")
    local path = args[1]
    if not path then return "usage: " .. M.usage("stat") end
    local st = stat(path)
    if not st then return "stat: " .. path .. ": no such file" end
    local when = ""
    if st.mtime and st.mtime > 0 then
        local ok, d = pcall(os.date, "%Y-%m-%d %H:%M:%S", st.mtime)
        when = ok and d or ""
    end
    return string.format("%s\n  type=%s size=%s (%s) mtime=%s", path, tostring(st.type),
        tostring(st.size or 0), M.human(st.size or 0), when ~= "" and when or "-")
end

function C.head(rest, ctx)
    local opts, args = parse_val(ctx.argv, "n", "")
    local path = args[1]
    if not path then return "usage: " .. M.usage("head") end
    local data, err = read(path)
    if not data then return "head: " .. tostring(err) end
    local n = tonumber(opts.n) or 10
    local out, i = {}, 0
    for line in (data .. "\n"):gmatch("(.-)\n") do
        i = i + 1
        if i > n then break end
        out[#out + 1] = line
    end
    return table.concat(out, "\n")
end

function C.tail(rest, ctx)
    local opts, args = parse_val(ctx.argv, "nc", "")
    local path = args[1]
    if not path then return "usage: " .. M.usage("tail") end
    local data, err = read(path)
    if not data then return "tail: " .. tostring(err) end
    if opts.c then
        local n = tonumber(opts.c) or 512
        if n >= #data then return data end
        return data:sub(#data - n + 1)
    end
    local n = tonumber(opts.n) or 10
    local all = text_lines(data)
    local from = math.max(1, #all - n + 1)
    local out = {}
    for i = from, #all do out[#out + 1] = all[i] end
    return table.concat(out, "\n")
end

function C.wc(rest, ctx)
    local opts, args = parse(ctx.argv, "lwc")
    local want_all = not (opts.l or opts.w or opts.c)
    local rows = {}
    local tl, tw, tc = 0, 0, 0
    each_input(args, function(data, path, err)
        if not data then
            rows[#rows + 1] = "wc: " .. path .. ": " .. tostring(err)
            return
        end
        local l = 0
        for _ in data:gmatch("\n") do l = l + 1 end
        if data:sub(-1) ~= "\n" and #data > 0 then l = l + 1 end
        local w = 0
        for _ in data:gmatch("%S+") do w = w + 1 end
        local c = #data
        tl, tw, tc = tl + l, tw + w, tc + c
        local parts = {}
        if want_all or opts.l then parts[#parts + 1] = tostring(l) end
        if want_all or opts.w then parts[#parts + 1] = tostring(w) end
        if want_all or opts.c then parts[#parts + 1] = tostring(c) end
        rows[#rows + 1] = table.concat(parts, " ") .. "  " .. path
    end)
    if #args > 1 then
        local parts = {}
        if want_all or opts.l then parts[#parts + 1] = tostring(tl) end
        if want_all or opts.w then parts[#parts + 1] = tostring(tw) end
        if want_all or opts.c then parts[#parts + 1] = tostring(tc) end
        rows[#rows + 1] = table.concat(parts, " ") .. "  total"
    end
    if #rows == 0 then return "usage: " .. M.usage("wc") end
    return table.concat(rows, "\n")
end

function C.grep(rest, ctx)
    local opts, args = parse(ctx.argv, "invEc")
    local pattern = args[1]
    if not pattern then return "usage: " .. M.usage("grep") end
    local files = {}
    for i = 2, #args do files[#files + 1] = args[i] end
    local needle = opts.i and pattern:lower() or pattern
    local shown, matched = 0, 0
    local rows = {}
    each_input(files, function(data, path, err)
        if not data then
            rows[#rows + 1] = "grep: " .. path .. ": " .. tostring(err)
            return
        end
        local n = 0
        for line in (data .. "\n"):gmatch("(.-)\n") do
            n = n + 1
            local hay = opts.i and line:lower() or line
            local hit
            if opts.E then
                hit = hay:find(needle) ~= nil
            else
                hit = hay:find(needle, 1, true) ~= nil
            end
            if opts.v then hit = not hit end
            if hit then
                matched = matched + 1
                if not opts.c then
                    local prefix = ""
                    if opts.n then prefix = prefix .. n .. ":" end
                    if #files > 1 then prefix = path .. ":" .. prefix end
                    rows[#rows + 1] = prefix .. line
                    shown = shown + 1
                end
            end
        end
    end)
    if opts.c then
        rows[#rows + 1] = tostring(matched)
    end
    if #rows == 0 then return "" end
    return table.concat(rows, "\n")
end

function C.sort(rest, ctx)
    local opts, args = parse(ctx.argv, "rnu")
    local path = args[1]
    if not path then return "usage: " .. M.usage("sort") end
    local data, err = read(path)
    if not data then return "sort: " .. tostring(err) end
    local lines = text_lines(data)
    if opts.n then
        for i, v in ipairs(lines) do
            local num = tonumber(v:match("^%s*([%-%d%.]+)"))
            lines[i] = { text = v, key = num or 0 }
        end
        table.sort(lines, function(a, b)
            if opts.r then return a.key > b.key end
            return a.key < b.key
        end)
        for i, v in ipairs(lines) do lines[i] = v.text end
    else
        table.sort(lines, function(a, b)
            if opts.r then return a > b end
            return a < b
        end)
    end
    if opts.u then
        local out = {}
        local last
        for _, v in ipairs(lines) do
            if v ~= last then out[#out + 1] = v end
            last = v
        end
        lines = out
    end
    return table.concat(lines, "\n")
end

function C.uniq(rest, ctx)
    local opts, args = parse(ctx.argv, "c")
    local path = args[1]
    if not path then return "usage: " .. M.usage("uniq") end
    local data, err = read(path)
    if not data then return "uniq: " .. tostring(err) end
    local out, last, count = {}, nil, 0
    local function flush()
        if last ~= nil then
            if opts.c then
                out[#out + 1] = string.format("%7d %s", count, last)
            else
                out[#out + 1] = last
            end
        end
    end
    for _, line in ipairs(text_lines(data)) do
        if line == last then
            count = count + 1
        else
            flush()
            last, count = line, 1
        end
    end
    flush()
    return table.concat(out, "\n")
end

function C.cut(rest, ctx)
    local opts, args = parse_val(ctx.argv, "df", "")
    local path = args[1]
    if not path then return "usage: " .. M.usage("cut") end
    local delim = opts.d or "\t"
    if #delim ~= 1 then return "cut: 只支持单字符分隔符" end
    local fields = {}
    for n in tostring(opts.f or "1"):gmatch("%d+") do fields[#fields + 1] = tonumber(n) end
    local data, err = read(path)
    if not data then return "cut: " .. tostring(err) end
    local out = {}
    for _, line in ipairs(text_lines(data)) do
        local cols = {}
        local start = 1
        while true do
            local p = line:find(delim, start, true)
            if not p then
                cols[#cols + 1] = line:sub(start)
                break
            end
            cols[#cols + 1] = line:sub(start, p - 1)
            start = p + 1
        end
        local picked = {}
        for _, idx in ipairs(fields) do picked[#picked + 1] = cols[idx] or "" end
        out[#out + 1] = table.concat(picked, delim)
    end
    return table.concat(out, "\n")
end

function C.df(rest, ctx)
    local ok, space = pcall(rt.space)
    if not ok or type(space) ~= "table" then return "df: rt.space 不可用" end
    local rows = { string.format("%-10s %10s %10s %10s", "mount", "total", "used", "free") }
    for _, name in ipairs({ "runtime", "sys", "data" }) do
        local s = space[name]
        if type(s) == "table" then
            rows[#rows + 1] = string.format("%-10s %10s %10s %10s", "/" .. name,
                M.human(s.total), M.human(s.used), M.human(s.free_bytes or s.free))
        end
    end
    return table.concat(rows, "\n")
end

function C.du(rest, ctx)
    local opts, args = parse(ctx.argv, "s")
    local root = args[1] or "/runtime"
    local total = 0
    local rows = {}
    if is_dir(root) then
        walk(root, function(full, name, kind, size)
            total = total + (size or 0)
            if not opts.s then rows[#rows + 1] = string.format("%8s  %s", M.human(size or 0), full) end
        end)
    else
        local st = stat(root)
        if not st then return "du: " .. root .. ": no such file" end
        total = st.size or 0
        if not opts.s then rows[#rows + 1] = string.format("%8s  %s", M.human(total), root) end
    end
    rows[#rows + 1] = string.format("%8s  %s (total)", M.human(total), root)
    return table.concat(rows, "\n")
end

function C.date(rest, ctx)
    local fmt = ctx.argv[1]
    if fmt and fmt:sub(1, 1) == "+" then fmt = fmt:sub(2) end
    fmt = fmt or "%Y-%m-%d %H:%M:%S %a"
    local ok, text = pcall(os.date, fmt)
    if not ok then return "date: " .. tostring(text) end
    if fmt == "%s" then return tostring(os.time()) end
    return text
end

function C.uptime(rest, ctx)
    local ok, info = pcall(sys.info)
    if not ok or type(info) ~= "table" then return "uptime: sys.info 不可用" end
    local up = tonumber(info.uptime_s) or 0
    return string.format("up %dh%02dm%02ds  heap %s free / %s min  psram %s free", math.floor(up / 3600),
        math.floor((up % 3600) / 60), up % 60, M.human(info.free_heap or 0), M.human(info.min_free_heap or 0),
        M.human(info.free_psram or 0))
end

function C.sleep(rest, ctx)
    local n = tonumber(ctx.argv[1])
    if not n then return "usage: " .. M.usage("sleep") end
    if n > 30 then n = 30 end
    if sys.delay then sys.delay(math.floor(n * 1000)) end
    return ""
end

local function hex2(b)
    return string.format("%02x", b)
end

function C.hexdump(rest, ctx)
    local opts, args = parse(ctx.argv, "C")
    local path = args[1]
    if not path then return "usage: " .. M.usage("hexdump") end
    local data, err = read(path)
    if not data then return "hexdump: " .. tostring(err) end
    local off = tonumber(args[2]) or 1
    local len = tonumber(args[3]) or 256
    if len > 1024 then len = 1024 end
    local out = {}
    local pos = off
    while pos <= #data and (#out * 16) < len do
        local chunk = data:sub(pos, math.min(pos + 15, #data))
        local hex, asc = {}, {}
        for i = 1, #chunk do
            local b = chunk:byte(i)
            hex[#hex + 1] = hex2(b)
            asc[#asc + 1] = (b >= 32 and b < 127) and string.char(b) or "."
        end
        out[#out + 1] = string.format("%08x  %-48s |%s|", pos - 1, table.concat(hex, " "),
            table.concat(asc))
        pos = pos + 16
    end
    return table.concat(out, "\n")
end

local B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"

local function b64encode(s)
    local out = {}
    local i = 1
    while i <= #s do
        local a, b, c = s:byte(i), s:byte(i + 1), s:byte(i + 2)
        local n = (a or 0) * 65536 + (b or 0) * 256 + (c or 0)
        local c1 = math.floor(n / 262144) % 64
        local c2 = math.floor(n / 4096) % 64
        local c3 = math.floor(n / 64) % 64
        local c4 = n % 64
        local quad = B64:sub(c1 + 1, c1 + 1) .. B64:sub(c2 + 1, c2 + 1)
        if b then quad = quad .. B64:sub(c3 + 1, c3 + 1) else quad = quad .. "=" end
        if c then quad = quad .. B64:sub(c4 + 1, c4 + 1) else quad = quad .. "=" end
        out[#out + 1] = quad
        i = i + 3
    end
    return table.concat(out)
end

local function b64decode(s)
    s = s:gsub("[^%w%+/=]", "")
    local map = {}
    for i = 1, 64 do map[B64:sub(i, i)] = i - 1 end
    local out, buf, bits = {}, 0, 0
    for i = 1, #s do
        local ch = s:sub(i, i)
        if ch ~= "=" then
            local v = map[ch]
            if v then
                buf = buf * 64 + v
                bits = bits + 6
                if bits >= 8 then
                    bits = bits - 8
                    local byte = math.floor(buf / (2 ^ bits)) % 256
                    out[#out + 1] = string.char(byte)
                end
            end
        end
    end
    return table.concat(out)
end

function C.base64(rest, ctx)
    local opts, args = parse_val(ctx.argv, "so", "")
    local data
    if opts.s then
        data = tostring(opts.s)
    else
        local path = args[1]
        if not path then return "usage: " .. M.usage("base64") end
        data = read(path)
        if not data then return "base64: 读不到 " .. tostring(path) end
    end
    local result = opts.d and b64decode(data) or b64encode(data)
    if opts.o then
        local ok, err = write(opts.o, result)
        if not ok then return "base64: " .. tostring(err) end
        return string.format("wrote %d bytes -> %s", #result, opts.o)
    end
    if #result > 2048 then return result:sub(1, 2048) .. "\n... (截断，用 -o 落盘看全量)" end
    return result
end

function C.sha256sum(rest, ctx)
    local ok, sha = pcall(require, "sha256")
    if not ok then return "sha256sum: sha256 库缺失" end
    local opts, args = parse_val(ctx.argv, "s", "")
    if opts.s then return sha.sha256(tostring(opts.s)) .. "  (string)" end
    if #args == 0 then return "usage: " .. M.usage("sha256sum") end
    local rows = {}
    for _, path in ipairs(args) do
        local data, err = read(path)
        if not data then
            rows[#rows + 1] = "sha256sum: " .. tostring(err)
        else
            rows[#rows + 1] = sha.sha256(data) .. "  " .. path
        end
    end
    return table.concat(rows, "\n")
end

local function http_get(url, timeout)
    local ok, res = pcall(net.http, "GET", url, nil, nil, timeout or 15000)
    if not ok then return nil, tostring(res) end
    if type(res) ~= "table" then return nil, "空响应" end
    if res.status and res.status >= 400 then
        return nil, string.format("HTTP %s", tostring(res.status))
    end
    return res
end

function C.wget(rest, ctx)
    local opts, args = parse_val(ctx.argv, "oO", "")
    local url = args[1]
    if not url then return "usage: " .. M.usage("wget") end
    if not url:match("^https?://") then url = "http://" .. url end
    local target = opts.o or opts.O
    if not target then
        local name = basename(url:gsub("%?.*$", ""))
        if name == "" or name == "/" then name = "index.html" end
        target = "/data/" .. name
    end
    -- 走流式下载：不把整个文件塞进 Lua 字符串，也绕开 net.http 的 64KB 上限
    if net.download then
        local ok, res = pcall(net.download, url, target, 30000)
        if not ok then return "wget: " .. tostring(res) end
        if type(res) ~= "table" then return "wget: " .. tostring(res) end
        return string.format("HTTP %s  %s bytes -> %s", tostring(res.status), tostring(res.size), target)
    end
    local res, err = http_get(url)
    if not res then return "wget: " .. tostring(err) end
    local body = res.body or ""
    local ok, werr = write(target, body)
    if not ok then return "wget: " .. tostring(werr) end
    return string.format("HTTP %s  %s  %d bytes -> %s", tostring(res.status), M.human(#body), #body, target)
end

function C.curl(rest, ctx)
    local opts, args = parse_val(ctx.argv, "Xdo", "")
    local url = args[1]
    if not url then return "usage: " .. M.usage("curl") end
    if not url:match("^https?://") then url = "http://" .. url end
    local method = opts.X or (opts.d and "POST" or "GET")
    -- -o 落盘：只对 GET 用流式；带方法/带 body 的请求还是走 net.http
    if opts.o and method == "GET" and net.download then
        local ok, res = pcall(net.download, url, opts.o, 30000)
        if not ok then return "curl: " .. tostring(res) end
        if type(res) ~= "table" then return "curl: " .. tostring(res) end
        return string.format("HTTP %s  %s bytes -> %s", tostring(res.status), tostring(res.size), opts.o)
    end
    local ok, res = pcall(net.http, method, url, opts.d, nil, 15000)
    if not ok then return "curl: " .. tostring(res) end
    if type(res) ~= "table" then return "curl: 空响应" end
    local body = res.body or ""
    if opts.o then
        local wok, werr = write(opts.o, body)
        if not wok then return "curl: " .. tostring(werr) end
        return string.format("HTTP %s  %d bytes -> %s", tostring(res.status), #body, opts.o)
    end
    local head = string.format("HTTP %s  %d bytes", tostring(res.status), #body)
    if #body > 1500 then body = body:sub(1, 1500) .. "\n... (截断，用 -o 落盘)" end
    return head .. "\n" .. body
end

function C.which(rest, ctx)
    local name = ctx.argv[1]
    if not name then return "usage: " .. M.usage("which") end
    if sys.which then
        local ok, path = pcall(sys.which, name)
        if ok and path then return tostring(path) end
    end
    if exists("/runtime/tools/" .. name .. ".lua") then return "/runtime/tools/" .. name .. ".lua" end
    return "which: " .. name .. " not found"
end

function C.tree(rest, ctx)
    local opts, args = parse(ctx.argv, "d")
    local root = args[1] or "/runtime"
    local depth = tonumber(args[2]) or 2
    if depth > 5 then depth = 5 end
    local rows = { root }
    local dirs, files = 0, 0
    local function rec(path, prefix, d)
        if d > depth then return end
        local items = list(path)
        table.sort(items, function(a, b)
            local an = (type(a) == "table") and a.name or tostring(a)
            local bn = (type(b) == "table") and b.name or tostring(b)
            return an < bn
        end)
        local n = 0
        for _, it in ipairs(items) do
            local name = (type(it) == "table") and it.name or tostring(it)
            local kind = (type(it) == "table") and (it.type or "file") or "file"
            n = n + 1
            local last = (n == #items)
            local branch = last and "`-- " or "|-- "
            if kind == "dir" then
                dirs = dirs + 1
                if opts.d then
                    rows[#rows + 1] = prefix .. branch .. name
                else
                    rows[#rows + 1] = prefix .. branch .. name .. "/"
                    rec(join(path, name), prefix .. (last and "    " or "|   "), d + 1)
                end
            else
                files = files + 1
                rows[#rows + 1] = prefix .. branch .. name
            end
        end
    end
    if is_dir(root) then rec(root, "", 1) end
    rows[#rows + 1] = string.format("(%d dirs, %d files)", dirs, files)
    return table.concat(rows, "\n")
end

function C.find(rest, ctx)
    local _, args = parse(ctx.argv, "")
    local root = args[1] or "/runtime"
    local pat = args[2] or "*"
    local lp = glob_to_pattern(pat)
    local rows = {}
    local function rec(path, d)
        if d > 6 then return end
        for _, it in ipairs(list(path)) do
            local name = (type(it) == "table") and it.name or tostring(it)
            local kind = (type(it) == "table") and (it.type or "file") or "file"
            local full = join(path, name)
            if name:lower():find(lp, 1, false) then
                rows[#rows + 1] = full
            end
            if kind == "dir" then rec(full, d + 1) end
        end
    end
    if is_dir(root) then
        rec(root, 1)
    elseif exists(root) and basename(root):lower():find(lp) then
        rows[#rows + 1] = root
    end
    if #rows == 0 then return "(no match: " .. pat .. ")" end
    return table.concat(rows, "\n")
end

function C.uname(rest, ctx)
    local ok, info = pcall(sys.info)
    if not ok or type(info) ~= "table" then return "uname: sys.info 不可用" end
    return string.format("%s rev%d %d-core  lua %s  idf %s", tostring(info.chip_model),
        tonumber(info.revision) or 0, tonumber(info.cores) or 1, tostring(info.lua_version),
        tostring(info.idf_version or "?"))
end

local TOOL_TEMPLATE = [[-- /runtime/tools/%s.lua  —— 由 newtool 生成，改完即生效（不用重编译）
--
-- 让 agent 自己长命令：这个文件是"创作空间"的入口。
-- 想加通用逻辑，写进 /runtime/lib/sh.lua 或 coreutils.lua 更省事；
-- 想加一条命令，就在这个文件里改 run()。
local M = { name = "%s", usage = "%s" }

function M.run(rest, ctx)
    local a = ctx.argv or {}
    if #a == 0 or a[1] == "-h" then return "usage: " .. M.usage end

    -- ctx.out 立刻回显（走当前 Job 的输出缓冲）
    -- ctx.argv 是切好的参数；rest 是原始尾巴（含空格，适合整段文本）
    local text = table.concat(a, " ")
    ctx.out("%s: " .. text)
    -- 返回字符串会被打印；返回数字当退出码；两者都不做也行
    return 0
end

return M
]]

function C.newtool(rest, ctx)
    local name = ctx.argv[1]
    if not name then return "usage: " .. M.usage("newtool") end
    if not name:match("^[%w_%-]+$") then return "newtool: 名字只能是字母数字 _ -" end
    local path = "/runtime/tools/" .. name .. ".lua"
    if exists(path) then return "newtool: " .. path .. " 已存在，先 rm 掉或换个名字" end
    local usage = rest:match("^%S+%s*(.*)$")
    if not usage or usage == "" then usage = name .. " <args...>" end
    local body = string.format(TOOL_TEMPLATE, name, name, usage, name)
    local ok, err = write(path, body)
    if not ok then return "newtool: " .. tostring(err) end
    return string.format("created %s\n改完直接敲 %s 就能用（tools 表有缓存，敲 `tools` 可刷新索引）", path, name)
end

function C.sh(rest, ctx)
    local shell = rawget(_G, "agent_shell_api")
    if not shell or type(shell.run) ~= "function" then return "sh: shell 尚未就绪" end
    local opts, args = parse_val(ctx.argv, "e", "")
    local out = ctx.out
    if opts.e then
        local rc = 0
        for line in tostring(opts.e):gmatch("[^;\n]+") do
            local s = line:match("^%s*(.-)%s*$")
            if s ~= "" then
                local r = shell.run(s, out)
                if type(r) == "number" and r ~= 0 then rc = r end
            end
        end
        return rc
    end
    local path = args[1]
    if not path then return "usage: " .. M.usage("sh") end
    if not path:match("^/") then path = "/runtime/shell/" .. path end
    local data, err = read(path)
    if not data then return "sh: " .. tostring(err) end
    local rc, n = 0, 0
    for line in (data .. "\n"):gmatch("(.-)\n") do
        local s = line:gsub("\r$", ""):match("^%s*(.-)%s*$")
        if s ~= "" and s:sub(1, 1) ~= "#" then
            n = n + 1
            local r = shell.run(s, out)
            if type(r) == "number" and r ~= 0 then
                rc = r
                out(string.format("sh: %s line %d rc=%d", path, n, r))
                break
            end
        end
    end
    return rc
end

-- ---------------------------------------------------------------- 分发

function M.run(name, rest, ctx)
    local fn = C[name]
    if not fn then return "coreutils: 未实现命令 " .. tostring(name) end
    local ok, res = pcall(fn, rest, ctx)
    if not ok then return tostring(name) .. ": " .. tostring(res) end
    return res
end

function M.commands()
    local names = {}
    for k in pairs(C) do names[#names + 1] = k end
    table.sort(names)
    return names
end

return M
)LUA";
const size_t kLibCoreutilsLuaLen = sizeof(kLibCoreutilsLua) - 1;

const char kLibNodeLua[] = R"LUA(-- /runtime/lib/node.lua —— 设备互联的 Lua 封装
--
-- 底层是 C 的 net.discover / net.node_call（UDP 一行文本协议，见 agent/agent_node.h）。
-- 这里只负责：拼帧、带密钥、把 "OK ..." / "ERR ..." 翻译成值和错误。
local M = {}

local CONF = "/data/node.conf"
local DEFAULT_PORT = 8899
local DISCOVER_TTL = 30   -- 发现结果缓存秒数，避免每条命令都广播一次

local seen = {}           -- ip -> { name=, t= }

-- 节点默认密钥 = 节点名最后 6 个字符（小写），和固件侧 DeriveKey() 完全一致。
-- 所以只要广播能发现到它，就能自己算出密钥，不用人工抄。
function M.key_for(name)
    if type(name) == "string" and #name > 6 then
        return name:sub(-6):lower()
    end
    return "xiaozhi"
end

-- 手工配置的密钥优先：/data/node.key > node.conf 里的 key=
local function local_key()
    local ok, data = pcall(fs.read, "/data/node.key")
    if ok and type(data) == "string" then
        local k = data:gsub("%s+$", "")
        if k ~= "" then return k end
    end
    local ok2, conf = pcall(fs.read, CONF)
    if ok2 and type(conf) == "string" then
        local k = conf:match("key=([^\r\n]+)")
        if k and k ~= "" then
            local v = k:gsub("%s+$", "")
            if v == "off" then return "" end     -- 对方彻底不开认证
            return v
        end
    end
    return nil
end

-- "1.2.3.4" 或 "1.2.3.4:8899"
local function split_ip(target)
    local ip, port = target:match("^([%d%.]+):(%d+)$")
    if ip then return ip, tonumber(port) end
    return target, DEFAULT_PORT
end

-- 广播发现：返回 { {name=,ip=,port=,chip=}, ... }，顺手刷新缓存
function M.discover(timeout_ms)
    local ok, list = pcall(net.discover, timeout_ms or 2500)
    if not ok or type(list) ~= "table" then return {} end
    local now = os.time()
    for _, n in ipairs(list) do
        if n.ip then seen[n.ip] = { name = n.name, t = now } end
    end
    return list
end

-- 找目标 ip 对应的密钥：本地配置 > 缓存 > 现场广播一次
local function key_for_ip(ip)
    local k = local_key()
    if k ~= nil then return k end

    local now = os.time()
    local c = seen[ip]
    if not c or (now - c.t) > DISCOVER_TTL then
        M.discover(1500)
        c = seen[ip]
    end
    if c then return M.key_for(c.name) end
    return nil            -- 找不到对方就干脆不等认证，让报文照发（对方 auth=off 时能通）
end

function M.frame(op, key, ...)
    local parts = { "XZ1", key or "xiaozhi", op }
    for _, v in ipairs({ ... }) do parts[#parts + 1] = tostring(v) end
    return table.concat(parts, " ")
end

function M.call(target, op, ...)
    local ip, port = split_ip(target)
    local key = key_for_ip(ip) or "xiaozhi"
    local ok, res = pcall(net.node_call, ip, M.frame(op, key, ...), port, 1500)
    if not ok then return nil, tostring(res) end
    if res == nil then return nil, "timeout（对方没上电 / 不在同一网段 / 没开节点模式）" end
    if res:sub(1, 3) == "ERR" then
        if res:find("auth", 1, true) then
            return nil, res .. "（密钥不对：对方的 key= 与节点名对不上，检查 /data/node.conf）"
        end
        return nil, res
    end
    return (res:gsub("^OK%s*", ""))
end

-- 把本机切成节点：写 /data/node.conf，下次开机 StartIfEnabled() 会起 UDP 服务。
-- 不传 key 就不写 key=，固件会按"名字后 6 位"自动生成。
function M.serve(enable, port, key)
    local mode = enable and "on" or "off"
    local lines = { "mode=" .. mode, "port=" .. tostring(port or DEFAULT_PORT) }
    if key and key ~= "" then lines[#lines + 1] = "key=" .. key end
    local ok, err = pcall(fs.write, CONF, table.concat(lines, "\n") .. "\n")
    if not ok then return nil, tostring(err) end
    return "mode=" .. mode .. "（重启后生效）"
end

return M
)LUA";
const size_t kLibNodeLuaLen = sizeof(kLibNodeLua) - 1;

const char kToolNodeLua[] = R"LUA(-- /runtime/tools/node.lua —— 设备互联命令行
--   node list                     广播找局域网里的节点（0.5 秒一喊，2.5 秒收）
--   node serve on [port] [key]    本机切成节点（写 /data/node.conf，重启生效）
--   node serve off                关掉节点模式
--   node <ip> info
--   node <ip> high|low|read|toggle <pin>
--   node <ip> pulse <pin> [us]
--   node <ip> mode <pin> out|out_od|in|in_pullup|in_pulldown
--   node <ip> adc <ch>
local N = require("node")
local M = { name = "node", usage = "node list | serve on|off [port] [key] | <ip> info|high|low|read|toggle|pulse|mode|adc ..." }

local function list_nodes()
    local nodes = N.discover(2500)
    if #nodes == 0 then
        return "没有发现节点。检查：1) 对方上电并连上同一个 WiFi 2) 对方 /data/node.conf 里写了 mode=on"
    end
    local out = { string.format("发现 %d 个节点：", #nodes) }
    for i, n in ipairs(nodes) do
        out[#out + 1] = string.format("  %d) %s  %s:%s  %s  key=%s", i, tostring(n.name),
            tostring(n.ip), tostring(n.port), tostring(n.chip), N.key_for(n.name))
    end
    return table.concat(out, "\n")
end

function M.run(rest, ctx)
    local a = ctx.argv or {}
    local sub = a[1]
    if not sub then return "usage: " .. M.usage end

    if sub == "list" then return list_nodes() end
    if sub == "serve" then
        local on = (a[2] == "on")
        local port = tonumber(a[3]) or 8899
        local key = a[4]
        local r, err = N.serve(on, port, key)
        if not r then return "serve failed: " .. tostring(err) end
        return r
    end

    local target = sub
    local op = a[2]
    if not op then
        local r, err = N.call(target, "i")
        if not r then return "node " .. target .. ": " .. tostring(err) end
        return r
    end

    local pin = a[3]
    local res, err
    if op == "info" then
        res, err = N.call(target, "i")
    elseif op == "read" then
        res, err = N.call(target, "r", pin)
    elseif op == "high" then
        res, err = N.call(target, "w", pin, 1)
    elseif op == "low" then
        res, err = N.call(target, "w", pin, 0)
    elseif op == "toggle" then
        res, err = N.call(target, "t", pin)
    elseif op == "pulse" then
        res, err = N.call(target, "p", pin, tonumber(a[4]) or 20000)
    elseif op == "mode" then
        res, err = N.call(target, "m", pin, a[4] or "out")
    elseif op == "adc" then
        res, err = N.call(target, "a", pin)
    else
        return "usage: " .. M.usage
    end
    if not res then return "node " .. target .. " " .. op .. ": " .. tostring(err) end
    return string.format("node %s %s %s -> %s", target, op, tostring(pin or ""), res)
end

return M
)LUA";
const size_t kToolNodeLuaLen = sizeof(kToolNodeLua) - 1;

const char kToolCapsLua[] = R"LUA(-- /runtime/tools/caps.lua —— 设备能力巡检（手动跑：caps [pin]）
--
-- 为什么不做成开机自检：写 GPIO 会动到正在被外设使用的脚（比如 I2C 的 SDA/SCL），
-- 开机时跑容易把屏/音频总线搞死。所以改成手动命令，默认避让常见总线脚。
--
-- 检查项：
--   gpio   选一个"大概率空闲"的脚做 写1→读1→写0→读0，再恢复输入
--   pin    无效脚必须被拒绝（S3 的 22-25 / 26-32）
--   net    dns / https 各一次（没联网就报 offline，不当故障）
--   fs     分区余量
local M = { name = "caps", usage = "caps [pin]  巡检 gpio / net / fs；pin 默认 33" }

local function gpio_check(pin)
    local out = {}
    local ok_mode = pcall(gpio.mode, pin, "out")
    if not ok_mode then
        return "gpio=missing（当前固件没有 gpio 绑定）"
    end
    local ok1 = pcall(gpio.write, pin, 1)
    local _, v1 = pcall(gpio.read, pin)
    pcall(gpio.write, pin, 0)
    local _, v0 = pcall(gpio.read, pin)
    pcall(gpio.mode, pin, "in")
    local line = string.format("gpio pin%d write=%s read1=%s read0=%s", pin,
        ok1 and "ok" or "fail", tostring(v1), tostring(v0))
    -- 无效脚必须报错
    local ok_bad, bad = pcall(gpio.write, 26, 1)
    local rejected = (not ok_bad) or bad == nil or bad == false
    out[#out + 1] = line
    out[#out + 1] = "pin26 " .. (rejected and "rejected(ok)" or "ACCEPTED(bug)")
    return table.concat(out, "\n  ")
end

local function net_check()
    if type(net) ~= "table" then return "net=missing（固件没编网络层）" end
    local okd, ip = pcall(net.dns, "www.baidu.com")
    if not okd or ip == nil then
        return "net=offline（" .. tostring(ip) .. "）"
    end
    local okh, res = pcall(net.http, "https://www.baidu.com", "HEAD", nil, nil, 3000)
    local https
    if okh and type(res) == "table" then
        https = "https=" .. tostring(res.status)
    else
        https = "https=fail(" .. tostring(res) .. ")"
    end
    return "dns=" .. tostring(ip) .. "  " .. https
end

local function fs_check()
    if type(sys) ~= "table" or type(sys.filesystem) ~= "function" then return "fs=?" end
    local ok, info = pcall(sys.filesystem)
    if not ok or type(info) ~= "table" then return "fs=?" end
    local parts = {}
    for name, v in pairs(info) do
        if type(v) == "table" and v.total then
            parts[#parts + 1] = string.format("%s %s/%sKB", tostring(name), tostring(v.used),
                tostring(v.total))
        end
    end
    table.sort(parts)
    return table.concat(parts, "  ")
end

function M.run(rest, ctx)
    local pin = tonumber((ctx.argv or {})[1]) or 33
    local lines = {
        "-- caps --",
        "  " .. gpio_check(math.floor(pin)),
        "  " .. net_check(),
        "  " .. fs_check(),
    }
    return table.concat(lines, "\n")
end

return M
)LUA";
const size_t kToolCapsLuaLen = sizeof(kToolCapsLua) - 1;

const char kLibDkjsonLua[] = R"LUA(-- Module options:
local always_try_using_lpeg = true
local register_global_module_table = false
local global_module_name = 'json'

--[==[

David Kolf's JSON module for Lua 5.1/5.2

Version 2.5


For the documentation see the corresponding readme.txt or visit
<http://dkolf.de/src/dkjson-lua.fsl/>.

You can contact the author by sending an e-mail to 'david' at the
domain 'dkolf.de'.


Copyright (C) 2010-2014 David Heiko Kolf

Permission is hereby granted, free of charge, to any person obtaining
a copy of this software and associated documentation files (the
"Software"), to deal in the Software without restriction, including
without limitation the rights to use, copy, modify, merge, publish,
distribute, sublicense, and/or sell copies of the Software, and to
permit persons to whom the Software is furnished to do so, subject to
the following conditions:

The above copyright notice and this permission notice shall be
included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS
BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.

--]==]

-- global dependencies:
local pairs, type, tostring, tonumber, getmetatable, setmetatable, rawset =
      pairs, type, tostring, tonumber, getmetatable, setmetatable, rawset
local error, require, pcall, select = error, require, pcall, select
local floor, huge = math.floor, math.huge
local strrep, gsub, strsub, strbyte, strchar, strfind, strlen, strformat =
      string.rep, string.gsub, string.sub, string.byte, string.char,
      string.find, string.len, string.format
local strmatch = string.match
local concat = table.concat

local json = { version = "dkjson 2.5" }

if register_global_module_table then
  _G[global_module_name] = json
end

local _ENV = nil -- blocking globals in Lua 5.2

pcall (function()
  -- Enable access to blocked metatables.
  -- Don't worry, this module doesn't change anything in them.
  local debmeta = require "debug".getmetatable
  if debmeta then getmetatable = debmeta end
end)

json.null = setmetatable ({}, {
  __tojson = function () return "null" end
})

local function isarray (tbl)
  local max, n, arraylen = 0, 0, 0
  for k,v in pairs (tbl) do
    if k == 'n' and type(v) == 'number' then
      arraylen = v
      if v > max then
        max = v
      end
    else
      if type(k) ~= 'number' or k < 1 or floor(k) ~= k then
        return false
      end
      if k > max then
        max = k
      end
      n = n + 1
    end
  end
  if max > 10 and max > arraylen and max > n * 2 then
    return false -- don't create an array with too many holes
  end
  return true, max
end

local escapecodes = {
  ["\""] = "\\\"", ["\\"] = "\\\\", ["\b"] = "\\b", ["\f"] = "\\f",
  ["\n"] = "\\n",  ["\r"] = "\\r",  ["\t"] = "\\t"
}

local function escapeutf8 (uchar)
  local value = escapecodes[uchar]
  if value then
    return value
  end
  local a, b, c, d = strbyte (uchar, 1, 4)
  a, b, c, d = a or 0, b or 0, c or 0, d or 0
  if a <= 0x7f then
    value = a
  elseif 0xc0 <= a and a <= 0xdf and b >= 0x80 then
    value = (a - 0xc0) * 0x40 + b - 0x80
  elseif 0xe0 <= a and a <= 0xef and b >= 0x80 and c >= 0x80 then
    value = ((a - 0xe0) * 0x40 + b - 0x80) * 0x40 + c - 0x80
  elseif 0xf0 <= a and a <= 0xf7 and b >= 0x80 and c >= 0x80 and d >= 0x80 then
    value = (((a - 0xf0) * 0x40 + b - 0x80) * 0x40 + c - 0x80) * 0x40 + d - 0x80
  else
    return ""
  end
  if value <= 0xffff then
    return strformat ("\\u%.4x", value)
  elseif value <= 0x10ffff then
    -- encode as UTF-16 surrogate pair
    value = value - 0x10000
    local highsur, lowsur = 0xD800 + floor (value/0x400), 0xDC00 + (value % 0x400)
    return strformat ("\\u%.4x\\u%.4x", highsur, lowsur)
  else
    return ""
  end
end

local function fsub (str, pattern, repl)
  -- gsub always builds a new string in a buffer, even when no match
  -- exists. First using find should be more efficient when most strings
  -- don't contain the pattern.
  if strfind (str, pattern) then
    return gsub (str, pattern, repl)
  else
    return str
  end
end

local function quotestring (value)
  -- based on the regexp "escapable" in https://github.com/douglascrockford/JSON-js
  value = fsub (value, "[%z\1-\31\"\\\127]", escapeutf8)
  if strfind (value, "[\194\216\220\225\226\239]") then
    value = fsub (value, "\194[\128-\159\173]", escapeutf8)
    value = fsub (value, "\216[\128-\132]", escapeutf8)
    value = fsub (value, "\220\143", escapeutf8)
    value = fsub (value, "\225\158[\180\181]", escapeutf8)
    value = fsub (value, "\226\128[\140-\143\168-\175]", escapeutf8)
    value = fsub (value, "\226\129[\160-\175]", escapeutf8)
    value = fsub (value, "\239\187\191", escapeutf8)
    value = fsub (value, "\239\191[\176-\191]", escapeutf8)
  end
  return "\"" .. value .. "\""
end
json.quotestring = quotestring

local function replace(str, o, n)
  local i, j = strfind (str, o, 1, true)
  if i then
    return strsub(str, 1, i-1) .. n .. strsub(str, j+1, -1)
  else
    return str
  end
end

-- locale independent num2str and str2num functions
local decpoint, numfilter

local function updatedecpoint ()
  decpoint = strmatch(tostring(0.5), "([^05+])")
  -- build a filter that can be used to remove group separators
  numfilter = "[^0-9%-%+eE" .. gsub(decpoint, "[%^%$%(%)%%%.%[%]%*%+%-%?]", "%%%0") .. "]+"
end

updatedecpoint()

local function num2str (num)
  return replace(fsub(tostring(num), numfilter, ""), decpoint, ".")
end

local function str2num (str)
  local num = tonumber(replace(str, ".", decpoint))
  if not num then
    updatedecpoint()
    num = tonumber(replace(str, ".", decpoint))
  end
  return num
end

local function addnewline2 (level, buffer, buflen)
  buffer[buflen+1] = "\n"
  buffer[buflen+2] = strrep ("  ", level)
  buflen = buflen + 2
  return buflen
end

function json.addnewline (state)
  if state.indent then
    state.bufferlen = addnewline2 (state.level or 0,
                           state.buffer, state.bufferlen or #(state.buffer))
  end
end

local encode2 -- forward declaration

local function addpair (key, value, prev, indent, level, buffer, buflen, tables, globalorder, state)
  local kt = type (key)
  if kt ~= 'string' and kt ~= 'number' then
    return nil, "type '" .. kt .. "' is not supported as a key by JSON."
  end
  if prev then
    buflen = buflen + 1
    buffer[buflen] = ","
  end
  if indent then
    buflen = addnewline2 (level, buffer, buflen)
  end
  buffer[buflen+1] = quotestring (key)
  buffer[buflen+2] = ":"
  return encode2 (value, indent, level, buffer, buflen + 2, tables, globalorder, state)
end

local function appendcustom(res, buffer, state)
  local buflen = state.bufferlen
  if type (res) == 'string' then
    buflen = buflen + 1
    buffer[buflen] = res
  end
  return buflen
end

local function exception(reason, value, state, buffer, buflen, defaultmessage)
  defaultmessage = defaultmessage or reason
  local handler = state.exception
  if not handler then
    return nil, defaultmessage
  else
    state.bufferlen = buflen
    local ret, msg = handler (reason, value, state, defaultmessage)
    if not ret then return nil, msg or defaultmessage end
    return appendcustom(ret, buffer, state)
  end
end

function json.encodeexception(reason, value, state, defaultmessage)
  return quotestring("<" .. defaultmessage .. ">")
end

encode2 = function (value, indent, level, buffer, buflen, tables, globalorder, state)
  local valtype = type (value)
  local valmeta = getmetatable (value)
  valmeta = type (valmeta) == 'table' and valmeta -- only tables
  local valtojson = valmeta and valmeta.__tojson
  if valtojson then
    if tables[value] then
      return exception('reference cycle', value, state, buffer, buflen)
    end
    tables[value] = true
    state.bufferlen = buflen
    local ret, msg = valtojson (value, state)
    if not ret then return exception('custom encoder failed', value, state, buffer, buflen, msg) end
    tables[value] = nil
    buflen = appendcustom(ret, buffer, state)
  elseif value == nil then
    buflen = buflen + 1
    buffer[buflen] = "null"
  elseif valtype == 'number' then
    local s
    if value ~= value or value >= huge or -value >= huge then
      -- This is the behaviour of the original JSON implementation.
      s = "null"
    else
      s = num2str (value)
    end
    buflen = buflen + 1
    buffer[buflen] = s
  elseif valtype == 'boolean' then
    buflen = buflen + 1
    buffer[buflen] = value and "true" or "false"
  elseif valtype == 'string' then
    buflen = buflen + 1
    buffer[buflen] = quotestring (value)
  elseif valtype == 'table' then
    if tables[value] then
      return exception('reference cycle', value, state, buffer, buflen)
    end
    tables[value] = true
    level = level + 1
    local isa, n = isarray (value)
    if n == 0 and valmeta and valmeta.__jsontype == 'object' then
      isa = false
    end
    local msg
    if isa then -- JSON array
      buflen = buflen + 1
      buffer[buflen] = "["
      for i = 1, n do
        buflen, msg = encode2 (value[i], indent, level, buffer, buflen, tables, globalorder, state)
        if not buflen then return nil, msg end
        if i < n then
          buflen = buflen + 1
          buffer[buflen] = ","
        end
      end
      buflen = buflen + 1
      buffer[buflen] = "]"
    else -- JSON object
      local prev = false
      buflen = buflen + 1
      buffer[buflen] = "{"
      local order = valmeta and valmeta.__jsonorder or globalorder
      if order then
        local used = {}
        n = #order
        for i = 1, n do
          local k = order[i]
          local v = value[k]
          if v then
            used[k] = true
            buflen, msg = addpair (k, v, prev, indent, level, buffer, buflen, tables, globalorder, state)
            prev = true -- add a seperator before the next element
          end
        end
        for k,v in pairs (value) do
          if not used[k] then
            buflen, msg = addpair (k, v, prev, indent, level, buffer, buflen, tables, globalorder, state)
            if not buflen then return nil, msg end
            prev = true -- add a seperator before the next element
          end
        end
      else -- unordered
        for k,v in pairs (value) do
          buflen, msg = addpair (k, v, prev, indent, level, buffer, buflen, tables, globalorder, state)
          if not buflen then return nil, msg end
          prev = true -- add a seperator before the next element
        end
      end
      if indent then
        buflen = addnewline2 (level - 1, buffer, buflen)
      end
      buflen = buflen + 1
      buffer[buflen] = "}"
    end
    tables[value] = nil
  else
    return exception ('unsupported type', value, state, buffer, buflen,
      "type '" .. valtype .. "' is not supported by JSON.")
  end
  return buflen
end

function json.encode (value, state)
  state = state or {}
  local oldbuffer = state.buffer
  local buffer = oldbuffer or {}
  state.buffer = buffer
  updatedecpoint()
  local ret, msg = encode2 (value, state.indent, state.level or 0,
                   buffer, state.bufferlen or 0, state.tables or {}, state.keyorder, state)
  if not ret then
    error (msg, 2)
  elseif oldbuffer == buffer then
    state.bufferlen = ret
    return true
  else
    state.bufferlen = nil
    state.buffer = nil
    return concat (buffer)
  end
end

local function loc (str, where)
  local line, pos, linepos = 1, 1, 0
  while true do
    pos = strfind (str, "\n", pos, true)
    if pos and pos < where then
      line = line + 1
      linepos = pos
      pos = pos + 1
    else
      break
    end
  end
  return "line " .. line .. ", column " .. (where - linepos)
end

local function unterminated (str, what, where)
  return nil, strlen (str) + 1, "unterminated " .. what .. " at " .. loc (str, where)
end

local function scanwhite (str, pos)
  while true do
    pos = strfind (str, "%S", pos)
    if not pos then return nil end
    local sub2 = strsub (str, pos, pos + 1)
    if sub2 == "\239\187" and strsub (str, pos + 2, pos + 2) == "\191" then
      -- UTF-8 Byte Order Mark
      pos = pos + 3
    elseif sub2 == "//" then
      pos = strfind (str, "[\n\r]", pos + 2)
      if not pos then return nil end
    elseif sub2 == "/*" then
      pos = strfind (str, "*/", pos + 2)
      if not pos then return nil end
      pos = pos + 2
    else
      return pos
    end
  end
end

local escapechars = {
  ["\""] = "\"", ["\\"] = "\\", ["/"] = "/", ["b"] = "\b", ["f"] = "\f",
  ["n"] = "\n", ["r"] = "\r", ["t"] = "\t"
}

local function unichar (value)
  if value < 0 then
    return nil
  elseif value <= 0x007f then
    return strchar (value)
  elseif value <= 0x07ff then
    return strchar (0xc0 + floor(value/0x40),
                    0x80 + (floor(value) % 0x40))
  elseif value <= 0xffff then
    return strchar (0xe0 + floor(value/0x1000),
                    0x80 + (floor(value/0x40) % 0x40),
                    0x80 + (floor(value) % 0x40))
  elseif value <= 0x10ffff then
    return strchar (0xf0 + floor(value/0x40000),
                    0x80 + (floor(value/0x1000) % 0x40),
                    0x80 + (floor(value/0x40) % 0x40),
                    0x80 + (floor(value) % 0x40))
  else
    return nil
  end
end

local function scanstring (str, pos)
  local lastpos = pos + 1
  local buffer, n = {}, 0
  while true do
    local nextpos = strfind (str, "[\"\\]", lastpos)
    if not nextpos then
      return unterminated (str, "string", pos)
    end
    if nextpos > lastpos then
      n = n + 1
      buffer[n] = strsub (str, lastpos, nextpos - 1)
    end
    if strsub (str, nextpos, nextpos) == "\"" then
      lastpos = nextpos + 1
      break
    else
      local escchar = strsub (str, nextpos + 1, nextpos + 1)
      local value
      if escchar == "u" then
        value = tonumber (strsub (str, nextpos + 2, nextpos + 5), 16)
        if value then
          local value2
          if 0xD800 <= value and value <= 0xDBff then
            -- we have the high surrogate of UTF-16. Check if there is a
            -- low surrogate escaped nearby to combine them.
            if strsub (str, nextpos + 6, nextpos + 7) == "\\u" then
              value2 = tonumber (strsub (str, nextpos + 8, nextpos + 11), 16)
              if value2 and 0xDC00 <= value2 and value2 <= 0xDFFF then
                value = (value - 0xD800)  * 0x400 + (value2 - 0xDC00) + 0x10000
              else
                value2 = nil -- in case it was out of range for a low surrogate
              end
            end
          end
          value = value and unichar (value)
          if value then
            if value2 then
              lastpos = nextpos + 12
            else
              lastpos = nextpos + 6
            end
          end
        end
      end
      if not value then
        value = escapechars[escchar] or escchar
        lastpos = nextpos + 2
      end
      n = n + 1
      buffer[n] = value
    end
  end
  if n == 1 then
    return buffer[1], lastpos
  elseif n > 1 then
    return concat (buffer), lastpos
  else
    return "", lastpos
  end
end

local scanvalue -- forward declaration

local function scantable (what, closechar, str, startpos, nullval, objectmeta, arraymeta)
  local len = strlen (str)
  local tbl, n = {}, 0
  local pos = startpos + 1
  if what == 'object' then
    setmetatable (tbl, objectmeta)
  else
    setmetatable (tbl, arraymeta)
  end
  while true do
    pos = scanwhite (str, pos)
    if not pos then return unterminated (str, what, startpos) end
    local char = strsub (str, pos, pos)
    if char == closechar then
      return tbl, pos + 1
    end
    local val1, err
    val1, pos, err = scanvalue (str, pos, nullval, objectmeta, arraymeta)
    if err then return nil, pos, err end
    pos = scanwhite (str, pos)
    if not pos then return unterminated (str, what, startpos) end
    char = strsub (str, pos, pos)
    if char == ":" then
      if val1 == nil then
        return nil, pos, "cannot use nil as table index (at " .. loc (str, pos) .. ")"
      end
      pos = scanwhite (str, pos + 1)
      if not pos then return unterminated (str, what, startpos) end
      local val2
      val2, pos, err = scanvalue (str, pos, nullval, objectmeta, arraymeta)
      if err then return nil, pos, err end
      tbl[val1] = val2
      pos = scanwhite (str, pos)
      if not pos then return unterminated (str, what, startpos) end
      char = strsub (str, pos, pos)
    else
      n = n + 1
      tbl[n] = val1
    end
    if char == "," then
      pos = pos + 1
    end
  end
end

scanvalue = function (str, pos, nullval, objectmeta, arraymeta)
  pos = pos or 1
  pos = scanwhite (str, pos)
  if not pos then
    return nil, strlen (str) + 1, "no valid JSON value (reached the end)"
  end
  local char = strsub (str, pos, pos)
  if char == "{" then
    return scantable ('object', "}", str, pos, nullval, objectmeta, arraymeta)
  elseif char == "[" then
    return scantable ('array', "]", str, pos, nullval, objectmeta, arraymeta)
  elseif char == "\"" then
    return scanstring (str, pos)
  else
    local pstart, pend = strfind (str, "^%-?[%d%.]+[eE]?[%+%-]?%d*", pos)
    if pstart then
      local number = str2num (strsub (str, pstart, pend))
      if number then
        return number, pend + 1
      end
    end
    pstart, pend = strfind (str, "^%a%w*", pos)
    if pstart then
      local name = strsub (str, pstart, pend)
      if name == "true" then
        return true, pend + 1
      elseif name == "false" then
        return false, pend + 1
      elseif name == "null" then
        return nullval, pend + 1
      end
    end
    return nil, pos, "no valid JSON value at " .. loc (str, pos)
  end
end

local function optionalmetatables(...)
  if select("#", ...) > 0 then
    return ...
  else
    return {__jsontype = 'object'}, {__jsontype = 'array'}
  end
end

function json.decode (str, pos, nullval, ...)
  local objectmeta, arraymeta = optionalmetatables(...)
  return scanvalue (str, pos, nullval, objectmeta, arraymeta)
end

function json.use_lpeg ()
  local g = require ("lpeg")

  if g.version() == "0.11" then
    error "due to a bug in LPeg 0.11, it cannot be used for JSON matching"
  end

  local pegmatch = g.match
  local P, S, R = g.P, g.S, g.R

  local function ErrorCall (str, pos, msg, state)
    if not state.msg then
      state.msg = msg .. " at " .. loc (str, pos)
      state.pos = pos
    end
    return false
  end

  local function Err (msg)
    return g.Cmt (g.Cc (msg) * g.Carg (2), ErrorCall)
  end

  local SingleLineComment = P"//" * (1 - S"\n\r")^0
  local MultiLineComment = P"/*" * (1 - P"*/")^0 * P"*/"
  local Space = (S" \n\r\t" + P"\239\187\191" + SingleLineComment + MultiLineComment)^0

  local PlainChar = 1 - S"\"\\\n\r"
  local EscapeSequence = (P"\\" * g.C (S"\"\\/bfnrt" + Err "unsupported escape sequence")) / escapechars
  local HexDigit = R("09", "af", "AF")
  local function UTF16Surrogate (match, pos, high, low)
    high, low = tonumber (high, 16), tonumber (low, 16)
    if 0xD800 <= high and high <= 0xDBff and 0xDC00 <= low and low <= 0xDFFF then
      return true, unichar ((high - 0xD800)  * 0x400 + (low - 0xDC00) + 0x10000)
    else
      return false
    end
  end
  local function UTF16BMP (hex)
    return unichar (tonumber (hex, 16))
  end
  local U16Sequence = (P"\\u" * g.C (HexDigit * HexDigit * HexDigit * HexDigit))
  local UnicodeEscape = g.Cmt (U16Sequence * U16Sequence, UTF16Surrogate) + U16Sequence/UTF16BMP
  local Char = UnicodeEscape + EscapeSequence + PlainChar
  local String = P"\"" * g.Cs (Char ^ 0) * (P"\"" + Err "unterminated string")
  local Integer = P"-"^(-1) * (P"0" + (R"19" * R"09"^0))
  local Fractal = P"." * R"09"^0
  local Exponent = (S"eE") * (S"+-")^(-1) * R"09"^1
  local Number = (Integer * Fractal^(-1) * Exponent^(-1))/str2num
  local Constant = P"true" * g.Cc (true) + P"false" * g.Cc (false) + P"null" * g.Carg (1)
  local SimpleValue = Number + String + Constant
  local ArrayContent, ObjectContent

  -- The functions parsearray and parseobject parse only a single value/pair
  -- at a time and store them directly to avoid hitting the LPeg limits.
  local function parsearray (str, pos, nullval, state)
    local obj, cont
    local npos
    local t, nt = {}, 0
    repeat
      obj, cont, npos = pegmatch (ArrayContent, str, pos, nullval, state)
      if not npos then break end
      pos = npos
      nt = nt + 1
      t[nt] = obj
    until cont == 'last'
    return pos, setmetatable (t, state.arraymeta)
  end

  local function parseobject (str, pos, nullval, state)
    local obj, key, cont
    local npos
    local t = {}
    repeat
      key, obj, cont, npos = pegmatch (ObjectContent, str, pos, nullval, state)
      if not npos then break end
      pos = npos
      t[key] = obj
    until cont == 'last'
    return pos, setmetatable (t, state.objectmeta)
  end

  local Array = P"[" * g.Cmt (g.Carg(1) * g.Carg(2), parsearray) * Space * (P"]" + Err "']' expected")
  local Object = P"{" * g.Cmt (g.Carg(1) * g.Carg(2), parseobject) * Space * (P"}" + Err "'}' expected")
  local Value = Space * (Array + Object + SimpleValue)
  local ExpectedValue = Value + Space * Err "value expected"
  ArrayContent = Value * Space * (P"," * g.Cc'cont' + g.Cc'last') * g.Cp()
  local Pair = g.Cg (Space * String * Space * (P":" + Err "colon expected") * ExpectedValue)
  ObjectContent = Pair * Space * (P"," * g.Cc'cont' + g.Cc'last') * g.Cp()
  local DecodeValue = ExpectedValue * g.Cp ()

  function json.decode (str, pos, nullval, ...)
    local state = {}
    state.objectmeta, state.arraymeta = optionalmetatables(...)
    local obj, retpos = pegmatch (DecodeValue, str, pos, nullval, state)
    if state.msg then
      return nil, state.pos, state.msg
    else
      return obj, retpos
    end
  end

  -- use this function only once:
  json.use_lpeg = function () return json end

  json.using_lpeg = true

  return json -- so you can get the module using json = require "dkjson".use_lpeg()
end

if always_try_using_lpeg then
  pcall (json.use_lpeg)
end

return json

)LUA";
const size_t kLibDkjsonLuaLen = sizeof(kLibDkjsonLua) - 1;

const char kLibJsonLua[] = R"LUA(-- /runtime/lib/json.lua —— require("json") 的兼容入口
--
-- 设备上全局本来就有原生 json.encode/json.decode（cJSON），
-- 但很多 Lua 代码习惯 require("json")（cjson 风格）或 require("dkjson")。
-- 这里把两条路都对上：require("json") / require("cjson") 都拿到 cjson 风格的表，
-- 真正需要 dkjson 的特性（null、indent、更宽的数值处理）时 require("dkjson")。
local M = {}

local function native()
    return rawget(_G, "json")
end

function M.encode(v)
    local j = native()
    if j and j.encode then return j.encode(v) end
    local ok, dk = pcall(require, "dkjson")
    if not ok then error("json.encode: 没有可用的编码器", 2) end
    return dk.encode(v)
end

function M.decode(s)
    local j = native()
    if j and j.decode then return j.decode(s) end
    local ok, dk = pcall(require, "dkjson")
    if not ok then error("json.decode: 没有可用的解码器", 2) end
    local v = dk.decode(s)
    return v
end

M.null = require("dkjson").null

return M
)LUA";
const size_t kLibJsonLuaLen = sizeof(kLibJsonLua) - 1;

const char kLibLfsLua[] = R"LUA(-- /runtime/lib/lfs.lua —— LuaFileSystem 兼容层（纯 Lua，走 rt.fs）
--
-- 不是原版 lfs 的 C 扩展，是把同一套 API 落在设备的 VFS 上：
--   lfs.attributes(path) -> {mode="file"|"directory", size=, modification=, ...} | nil, err
--   lfs.dir(path)        -> 迭代器，产出 "."、".." 和目录项名字
--   lfs.mkdir(path)      -> true | nil, err
--   lfs.rmdir(path)      -> true | nil, err
--   lfs.remove(path)     -> 删文件（原版 lfs 没有，这里补上）
--   lfs.touch(path)      -> 建空文件/更新时间戳
--   lfs.currentdir()     -> "/"（设备只有一个根）
--   lfs.chdir/setmode    -> 空操作，返回 true（设备上没意义，但让老代码不炸）
local M = { _VERSION = "LuaFileSystem 1.8.0 (device shim)", _NAME = "lfs" }

local function fs()
    return (rt and rt.fs) or {}
end

local function exists(path)
    if type(fs().exists) == "function" then
        local ok, v = pcall(fs().exists, path)
        return ok and v or false
    end
    local ok, st = pcall(fs().stat, path)
    return ok and st ~= nil
end

function M.attributes(path, field)
    if type(path) ~= "string" then return nil, "path must be a string" end
    local ok, st = pcall(function() return fs().stat(path) end)
    if not ok or st == nil then
        -- SPIFFS 是扁平文件系统：目录是虚拟的，stat("/data") 这类挂载根会失败，
        -- 但能 list 出来就一定是个目录。所以 stat 失败时用 list 兜一层。
        local is_dir = false
        if type(fs().list) == "function" then
            local lok, items = pcall(fs().list, path)
            is_dir = lok and items ~= nil
        end
        if not is_dir then
            return nil, string.format("%s: No such file or directory", path)
        end
        st = { type = "dir", size = 0, mtime = 0 }
    end
    local t = {
        mode = (st.type == "dir") and "directory" or "file",
        size = tonumber(st.size) or 0,
        modification = tonumber(st.mtime) or 0,
        access = tonumber(st.mtime) or 0,
        change = tonumber(st.mtime) or 0,
        dev = 0,
        ino = 0,
        nlink = 1,
        uid = 0,
        gid = 0,
        permissions = (st.type == "dir") and "rwxr-xr-x" or "rw-r--r--",
        blocks = 0,
        blksize = 512,
    }
    if field then return t[field] end
    return t
end

function M.dir(path)
    if type(path) ~= "string" then path = "/" end
    local list, err = nil, nil
    if type(fs().list) == "function" then
        local ok, v = pcall(fs().list, path)
        if ok then list = v else err = tostring(v) end
    end
    local names, i = { ".", ".." }, 0
    if list then
        for _, e in ipairs(list) do
            names[#names + 1] = e.name or tostring(e)
        end
    end
    return function()
        i = i + 1
        local n = names[i]
        if n == nil and err then
            local e = err
            err = nil
            return nil, e
        end
        return n
    end
end

function M.mkdir(path)
    local ok, r = pcall(fs().mkdir, path)
    if ok and r then return true end
    -- 已经存在也算成功，跟 lfs 一致
    if exists(path) then return true end
    return nil, string.format("%s: cannot create directory", tostring(path))
end

function M.rmdir(path)
    local st = M.attributes(path)
    if st and st.mode ~= "directory" then
        return nil, string.format("%s: Not a directory", tostring(path))
    end
    local ok, r = pcall(fs().remove, path)
    if ok and r then return true end
    return nil, string.format("%s: cannot remove directory", tostring(path))
end

function M.remove(path)
    local ok, r = pcall(fs().remove, path)
    if ok and r then return true end
    return nil, string.format("%s: cannot remove", tostring(path))
end

function M.touch(path)
    local ok = type(fs().write) == "function" and select(1, pcall(fs().write, path, ""))
    if ok then return true end
    return nil, string.format("%s: cannot touch", tostring(path))
end

function M.currentdir() return "/" end
function M.chdir(_) return true end
function M.setmode(_) return true end
function M.symlinkattributes(path, field) return M.attributes(path, field) end
function M.link(_) return nil, "link: not supported on device" end

return M
)LUA";
const size_t kLibLfsLuaLen = sizeof(kLibLfsLua) - 1;

const char kLibStructLua[] = R"LUA(-- /runtime/lib/struct.lua —— struct 兼容层（落在 Lua 5.4 的 string.pack 上）
--
-- 原版 struct 是 Roberto 写的纯 Lua 实现，格式串和 string.pack 基本一致
-- （b/B/h/H/i/I/l/L/f/d/c<n>/x/z/s<n> ...），所以设备上不必再背一份实现，
-- 直接转给 5.4 的 string.pack/unpack，行为与官方版对齐，还更快。
--
--   struct.pack(fmt, ...)           -> packed [, next_offset]
--   struct.packinto(fmt, off, ...)  -> packed [, 写入后的 offset]
--   struct.unpack(fmt, s[, offset]) -> v1, v2, ..., next_offset
--   struct.size(fmt)                -> 字节数
local M = { _VERSION = "struct 1.0 (device shim over string.pack)" }

local unpack = table.unpack or unpack

function M.pack(fmt, ...)
    -- 注意：不能靠"第一个参数是不是数字"来判断 offset —— 那样
    -- struct.pack(">I2", 0x1234) 里的 0x1234 会被当成偏移吞掉。
    -- 官方 struct 本来也只有 pack(fmt, ...)，这里保持同样的签名。
    local n = select("#", ...)
    local data = string.pack(fmt, ...)
    return data, 1 + #data
end

function M.packinto(fmt, offset, ...)
    -- 需要往已有缓冲里写某一段时用这个（显式给偏移，不再猜）
    local off = math.floor(offset)
    local data = string.pack(fmt, ...)
    return data, off + #data
end

function M.unpack(fmt, s, init)
    local base = init and math.floor(init) or 1
    local res = table.pack(string.unpack(fmt, s, base))
    res[res.n + 1] = res[res.n]          -- 最后一个返回值变成新的 offset
    res.n = res.n + 1
    return unpack(res, 1, res.n)
end

function M.size(fmt)
    local ok, n = pcall(string.packsize, fmt)
    if ok then return n end
    -- 含 z / s 这类变长字段时没有固定大小，按官方语义返回 nil
    return nil
end

return M
)LUA";
const size_t kLibStructLuaLen = sizeof(kLibStructLua) - 1;

const char kLibReLua[] = R"LUA(--
-- Copyright 2007-2023, Lua.org & PUC-Rio  (see 'lpeg.html' for license)
-- written by Roberto Ierusalimschy
--

-- imported functions and modules
local tonumber, type, print, error = tonumber, type, print, error
local setmetatable = setmetatable
local m = require"lpeg"

-- 'm' will be used to parse expressions, and 'mm' will be used to
-- create expressions; that is, 're' runs on 'm', creating patterns
-- on 'mm'
local mm = m

-- patterns' metatable
local mt = getmetatable(mm.P(0))


local version = _VERSION

-- No more global accesses after this point
_ENV = nil     -- does no harm in Lua 5.1


local any = m.P(1)


-- Pre-defined names
local Predef = { nl = m.P"\n" }


local mem
local fmem
local gmem


local function updatelocale ()
  mm.locale(Predef)
  Predef.a = Predef.alpha
  Predef.c = Predef.cntrl
  Predef.d = Predef.digit
  Predef.g = Predef.graph
  Predef.l = Predef.lower
  Predef.p = Predef.punct
  Predef.s = Predef.space
  Predef.u = Predef.upper
  Predef.w = Predef.alnum
  Predef.x = Predef.xdigit
  Predef.A = any - Predef.a
  Predef.C = any - Predef.c
  Predef.D = any - Predef.d
  Predef.G = any - Predef.g
  Predef.L = any - Predef.l
  Predef.P = any - Predef.p
  Predef.S = any - Predef.s
  Predef.U = any - Predef.u
  Predef.W = any - Predef.w
  Predef.X = any - Predef.x
  mem = {}    -- restart memoization
  fmem = {}
  gmem = {}
  local mt = {__mode = "v"}
  setmetatable(mem, mt)
  setmetatable(fmem, mt)
  setmetatable(gmem, mt)
end


updatelocale()



local I = m.P(function (s,i) print(i, s:sub(1, i-1)); return i end)


local function patt_error (s, i)
  local msg = (#s < i + 20) and s:sub(i)
                             or s:sub(i,i+20) .. "..."
  msg = ("pattern error near '%s'"):format(msg)
  error(msg, 2)
end

local function mult (p, n)
  local np = mm.P(true)
  while n >= 1 do
    if n%2 >= 1 then np = np * p end
    p = p * p
    n = n/2
  end
  return np
end

local function equalcap (s, i, c)
  if type(c) ~= "string" then return nil end
  local e = #c + i
  if s:sub(i, e - 1) == c then return e else return nil end
end


local S = (Predef.space + "--" * (any - Predef.nl)^0)^0

local name = m.R("AZ", "az", "__") * m.R("AZ", "az", "__", "09")^0

local arrow = S * "<-"

local seq_follow = m.P"/" + ")" + "}" + ":}" + "~}" + "|}" + (name * arrow) + -1

name = m.C(name)


-- a defined name only have meaning in a given environment
local Def = name * m.Carg(1)


local function getdef (id, defs)
  local c = defs and defs[id]
  if not c then error("undefined name: " .. id) end
  return c
end

-- match a name and return a group of its corresponding definition
-- and 'f' (to be folded in 'Suffix')
local function defwithfunc (f)
  return m.Cg(Def / getdef * m.Cc(f))
end


local num = m.C(m.R"09"^1) * S / tonumber

local String = "'" * m.C((any - "'")^0) * "'" +
               '"' * m.C((any - '"')^0) * '"'


local defined = "%" * Def / function (c,Defs)
  local cat =  Defs and Defs[c] or Predef[c]
  if not cat then error ("name '" .. c .. "' undefined") end
  return cat
end

local Range = m.Cs(any * (m.P"-"/"") * (any - "]")) / mm.R

local item = (defined + Range + m.C(any)) / m.P

local Class =
    "["
  * (m.C(m.P"^"^-1))    -- optional complement symbol
  * (item * ((item % mt.__add) - "]")^0) /
                          function (c, p) return c == "^" and any - p or p end
  * "]"

local function adddef (t, k, exp)
  if t[k] then
    error("'"..k.."' already defined as a rule")
  else
    t[k] = exp
  end
  return t
end

local function firstdef (n, r) return adddef({n}, n, r) end


local function NT (n, b)
  if not b then
    error("rule '"..n.."' used outside a grammar")
  else return mm.V(n)
  end
end


local exp = m.P{ "Exp",
  Exp = S * ( m.V"Grammar"
            + m.V"Seq" * ("/" * S * m.V"Seq" % mt.__add)^0 );
  Seq = (m.Cc(m.P"") * (m.V"Prefix" % mt.__mul)^0)
        * (#seq_follow + patt_error);
  Prefix = "&" * S * m.V"Prefix" / mt.__len
         + "!" * S * m.V"Prefix" / mt.__unm
         + m.V"Suffix";
  Suffix = m.V"Primary" * S *
          ( ( m.P"+" * m.Cc(1, mt.__pow)
            + m.P"*" * m.Cc(0, mt.__pow)
            + m.P"?" * m.Cc(-1, mt.__pow)
            + "^" * ( m.Cg(num * m.Cc(mult))
                    + m.Cg(m.C(m.S"+-" * m.R"09"^1) * m.Cc(mt.__pow))
                    )
            + "->" * S * ( m.Cg((String + num) * m.Cc(mt.__div))
                         + m.P"{}" * m.Cc(nil, m.Ct)
                         + defwithfunc(mt.__div)
                         )
            + "=>" * S * defwithfunc(mm.Cmt)
            + ">>" * S * defwithfunc(mt.__mod)
            + "~>" * S * defwithfunc(mm.Cf)
            ) % function (a,b,f) return f(a,b) end * S
          )^0;
  Primary = "(" * m.V"Exp" * ")"
            + String / mm.P
            + Class
            + defined
            + "{:" * (name * ":" + m.Cc(nil)) * m.V"Exp" * ":}" /
                     function (n, p) return mm.Cg(p, n) end
            + "=" * name / function (n) return mm.Cmt(mm.Cb(n), equalcap) end
            + m.P"{}" / mm.Cp
            + "{~" * m.V"Exp" * "~}" / mm.Cs
            + "{|" * m.V"Exp" * "|}" / mm.Ct
            + "{" * m.V"Exp" * "}" / mm.C
            + m.P"." * m.Cc(any)
            + (name * -arrow + "<" * name * ">") * m.Cb("G") / NT;
  Definition = name * arrow * m.V"Exp";
  Grammar = m.Cg(m.Cc(true), "G") *
            ((m.V"Definition" / firstdef) * (m.V"Definition" % adddef)^0) / mm.P
}

local pattern = S * m.Cg(m.Cc(false), "G") * exp / mm.P * (-any + patt_error)


local function compile (p, defs)
  if mm.type(p) == "pattern" then return p end   -- already compiled
  local cp = pattern:match(p, 1, defs)
  if not cp then error("incorrect pattern", 3) end
  return cp
end

local function match (s, p, i)
  local cp = mem[p]
  if not cp then
    cp = compile(p)
    mem[p] = cp
  end
  return cp:match(s, i or 1)
end

local function find (s, p, i)
  local cp = fmem[p]
  if not cp then
    cp = compile(p) / 0
    cp = mm.P{ mm.Cp() * cp * mm.Cp() + 1 * mm.V(1) }
    fmem[p] = cp
  end
  local i, e = cp:match(s, i or 1)
  if i then return i, e - 1
  else return i
  end
end

local function gsub (s, p, rep)
  local g = gmem[p] or {}   -- ensure gmem[p] is not collected while here
  gmem[p] = g
  local cp = g[rep]
  if not cp then
    cp = compile(p)
    cp = mm.Cs((cp / rep + 1)^0)
    g[rep] = cp
  end
  return cp:match(s)
end


-- exported names
local re = {
  compile = compile,
  match = match,
  find = find,
  gsub = gsub,
  updatelocale = updatelocale,
}

if version == "Lua 5.1" then _G.re = re end

return re
)LUA";
const size_t kLibReLuaLen = sizeof(kLibReLua) - 1;

const char kLibSocketLua[] = R"LUA(-- /runtime/lib/socket.lua —— LuaSocket 兼容入口
--
-- 设备上没有裸 TCP 绑定（也不需要），所以 socket.* 里"能落到原生能力的部分"全给了：
--   clone：socket.http / socket.url / socket.ltn12 / socket.mime / socket.dns
--   socket.gettime / socket.sleep / socket.try / socket.skip
-- 拿不到的（socket.tcp / socket.connect / socket.bind / socket.select）会明确报错，
-- 并告诉你替代品：net.http、net.probe、net.dns，或者 fw 里的 mcp 通道。
local M = {
    _VERSION = "LuaSocket 3.1 (device port)",
    _DEBUG = false,
    BLOCKSIZE = 2048,
}

M.http = require("socket.http")
M.url = require("socket.url")
M.ltn12 = require("socket.ltn12")
M.mime = require("socket.mime")

local function now_ms()
    if sys and sys.millis then return sys.millis() end
    return os.time() * 1000
end

function M.gettime()
    return now_ms() / 1000
end

function M.sleep(sec)
    if sys and sys.delay then sys.delay(math.floor((tonumber(sec) or 0) * 1000)) end
end

function M.try(...)
    local v = select(1, ...)
    if not v then
        local err = select(2, ...)
        error(tostring(err or "socket.try: failure"), 2)
    end
    return ...
end

function M.skip(n, ...)
    return select((tonumber(n) or 0) + 1, ...)
end

M.dns = {
    toip = function(host)
        if net and net.dns then
            local ok, ip = pcall(net.dns, host)
            if ok and ip then return ip end
        end
        return nil, "dns.toip: 解析失败"
    end,
    gethostname = function() return "xiaozhi-claw" end,
    tohostname = function(ip) return ip end,
}

local function unavailable(name)
    return function()
        error(string.format("socket.%s: 设备没有裸 TCP/UDP 绑定，请用 net.http / net.probe / net.dns", name), 2)
    end
end

M.tcp = unavailable("tcp")
M.connect = unavailable("connect")
M.bind = unavailable("bind")
M.listen = unavailable("listen")
M.select = unavailable("select")
M.udp = unavailable("udp")

return M
)LUA";
const size_t kLibSocketLuaLen = sizeof(kLibSocketLua) - 1;

const char kLibSocketHttpLua[] = R"LUA(-- /runtime/lib/socket/http.lua —— LuaSocket 的 socket.http 兼容层（落在原生 net.http 上）
--
-- 真·LuaSocket 需要裸 TCP + 自己的 HTTP 状态机；设备上没有这东西，
-- 但固件里已经有 C 层的 esp_http_client（带 https / 自动重定向 / 根证书校验），
-- 所以这里把同一套调用签名映射过去。行为差异只有两处，都写在这里：
--   1) 不支持 keep-alive/长连接（每次 request 一个新的连接）；
--   2) 代理（HTTP_PROXY / proxy 参数）不生效，设备没有代理栈。
--
--   local http = require("socket.http")
--   local body, code, headers = http.request("http://example.com/")
--   http.request{ url = "...", method = "POST", source = ltn12.source.string(body),
--                 headers = { ["Content-Type"] = "application/json" }, sink = ltn12.sink.table(t) }
local url = require("socket.url")
local ltn12 = require("socket.ltn12")

local M = { _VERSION = "socket.http 3.1 (device port over net.http)", TIMEOUT = 30 }

local function read_source(src)
    if type(src) == "string" then return src end
    if type(src) == "table" then return table.concat(src) end
    if type(src) == "function" then
        local buf = {}
        while true do
            local chunk, err = src()
            if chunk == nil then
                if err then return nil, err end
                break
            end
            buf[#buf + 1] = tostring(chunk)
        end
        return table.concat(buf)
    end
    return nil
end

-- 两种调用都收：http.request(url[, body]) 与 http.request{...}
function M.request(u, body)
    if not net or not net.http then return nil, "net.http 未编译进固件" end

    local t
    if type(u) == "table" then
        t = u
    else
        t = { url = u }
        if body ~= nil then t.source = body; t.method = t.method or "POST" end
    end

    local target = t.url
    if not target and t.host then
        target = url.build(t)
    end
    if not target then return nil, "socket.http: 缺少 url" end

    local payload
    if t.source ~= nil then
        local ok, err = read_source(t.source)
        if not ok then return nil, err end
        payload = ok
    end
    local method = t.method or (payload and "POST") or "GET"

    local res, err = net.http({
        url = target,
        method = string.upper(method),
        body = payload or "",
        headers = t.headers,
        timeout = math.max(1000, math.floor((t.timeout or M.TIMEOUT) * 1000)),
        insecure = t.insecure,
    })
    if not res then return nil, err end

    local code = res.status
    local headers = t.headers_out or {}
    if res.tls then headers["x-tls"] = "1" end

    if t.sink then
        ltn12.pump.all(ltn12.source.string(res.body or ""), t.sink)
        return 1, code, headers
    end
    return res.body or "", code, headers
end

return M
)LUA";
const size_t kLibSocketHttpLuaLen = sizeof(kLibSocketHttpLua) - 1;

const char kLibSocketUrlLua[] = R"LUA(-- /runtime/lib/socket/url.lua —— LuaSocket 的 URL 解析/构造（纯 Lua，无依赖）
local M = { _VERSION = "socket.url 3.0 (device port)" }

function M.escape(s)
    return (tostring(s):gsub("([^%w%.%-%_~])", function(c)
        return string.format("%%%02X", string.byte(c))
    end))
end

function M.unescape(s)
    return (tostring(s):gsub("%%(%x%x)", function(h)
        return string.char(tonumber(h, 16))
    end))
end

function M.parse(u, default)
    if type(u) ~= "string" then return nil, "url must be a string" end
    default = default or {}
    local t = {}
    local rest = u
    local scheme, after = rest:match("^([%w%+%-%.]+)://(.*)$")
    if scheme then
        t.scheme = scheme:lower()
        rest = after
    elseif rest:match("^//") then
        rest = rest:sub(3)
    end

    -- authority / path
    local authority, path = rest:match("^([^/%?#]*)(.*)$")
    if authority and authority ~= "" then
        local userinfo, hostport = authority:match("^([^@]*)@(.*)$")
        if userinfo then
            t.user, t.password = userinfo:match("^([^:]*):?(.*)$")
        else
            hostport = authority
        end
        local host, port = hostport:match("^%[([^%]]+)%]:?(%d*)$")   -- IPv6
        if not host then
            host, port = hostport:match("^([^:]*):?(%d*)$")
        end
        t.host = host
        if port and port ~= "" then t.port = port end
    end
    rest = path or ""

    local frag
    rest, frag = rest:match("^([^#]*)#?(.*)$")
    if frag and frag ~= "" then t.fragment = frag end
    local query
    rest, query = rest:match("^([^%?]*)%??(.*)$")
    if query and query ~= "" then t.query = query end
    if rest ~= "" then t.path = rest end

    for k, v in pairs(default) do
        if t[k] == nil then t[k] = v end
    end
    return t
end

function M.build(t)
    local out = {}
    if t.scheme then out[#out + 1] = t.scheme .. "://" end
    if t.user then
        out[#out + 1] = t.user
        if t.password then out[#out + 1] = ":" .. t.password end
        out[#out + 1] = "@"
    end
    if t.host then
        if t.host:find(":", 1, true) then out[#out + 1] = "[" .. t.host .. "]" else out[#out + 1] = t.host end
    end
    if t.port then out[#out + 1] = ":" .. tostring(t.port) end
    out[#out + 1] = t.path or "/"
    if t.query then out[#out + 1] = "?" .. t.query end
    if t.fragment then out[#out + 1] = "#" .. t.fragment end
    return table.concat(out)
end

function M.absolute(base, rel)
    if tostring(rel):match("^%a[%w%+%-%.]*://") then return rel end
    local b = M.parse(base)
    if not b then return rel end
    if tostring(rel):sub(1, 1) == "/" then
        b.path, b.query, b.fragment = nil, nil, nil
        return M.build(b)
    end
    local dir = tostring(b.path or "/"):match("^(.*)/") or ""
    b.path = dir .. "/" .. rel
    return M.build(b)
end

function M.parse_path(p)
    local t = {}
    for k, v in tostring(p):gmatch("([^&=]+)=?([^&]*)") do
        t[M.unescape(k)] = M.unescape(v)
    end
    return t
end

return M
)LUA";
const size_t kLibSocketUrlLuaLen = sizeof(kLibSocketUrlLua) - 1;

const char kLibSocketLtn12Lua[] = R"LUA(-- /runtime/lib/socket/ltn12.lua —— LTN12 过滤器/泵（纯 Lua，够 http.request 用）
local M = { _VERSION = "LTN12 1.0.3 (device port)" }

-- ---------- sources ----------
local source = {}
M.source = source

function source.string(s)
    local done = false
    return function()
        if done then return nil end
        done = true
        return s
    end
end

function source.table(t)
    local i = 0
    return function()
        i = i + 1
        if t[i] == nil then return nil end
        return t[i]
    end
end

function source.empty()
    return function() return nil end
end

function source.error(msg)
    return function() return nil, msg end
end

-- ---------- sinks ----------
local sink = {}
M.sink = sink

function sink.table(t)
    t = t or {}
    return function(chunk, err)
        if chunk then t[#t + 1] = chunk end
        return 1
    end, t
end

function sink.null()
    return function() return 1 end
end

function sink.string()
    local buf = {}
    local f = function(chunk, err)
        if chunk then buf[#buf + 1] = chunk end
        return 1
    end
    return f, function() return table.concat(buf) end
end

function sink.simplify(s)
    return function(chunk, err)
        local ok = s(chunk, err)
        if chunk and ok == nil then return 1 end
        return ok
    end
end

function sink.close(s)
    return function(chunk, err)
        if not chunk and err then
            s(nil, err)
            return nil, err
        end
        return s(chunk, err)
    end
end

-- ---------- filters ----------
local filter = {}
M.filter = filter

function filter.cycle(low, extra, high)
    return function(chunk)
        local ret
        ret, low = low(chunk, extra)
        if high then ret = high(ret, extra) end
        return ret
    end
end

function filter.chain(...)
    local arg = { ... }
    local n = table.maxn and table.maxn(arg) or #arg
    return function(chunk)
        local ret = chunk
        for i = n, 1, -1 do
            ret = arg[i](ret)
        end
        return ret
    end
end

-- ---------- pump ----------
local pump = {}
M.pump = pump

function pump.step(src, snk)
    local chunk, src_err = src()
    local ret, snk_err = snk(chunk, src_err)
    if chunk and ret then return 1 end
    return nil, src_err or snk_err
end

function pump.all(src, snk, step)
    step = step or pump.step
    while true do
        local ret, err = step(src, snk)
        if not ret then
            if err then return nil, err end
            return 1
        end
    end
end

-- ---------- blt ----------
function M.blt(settings)
    local chunk = settings.chunk or 2048
    local src = settings.source
    local snk = settings.sink or sink.null()
    if settings.filter then src = filter.chain(settings.filter)(src) end
    return pump.all(src, snk)
end

return M
)LUA";
const size_t kLibSocketLtn12LuaLen = sizeof(kLibSocketLtn12Lua) - 1;

const char kLibSocketMimeLua[] = R"LUA(-- /runtime/lib/socket/mime.lua —— base64 / quoted-printable（纯 Lua）
local M = { _VERSION = "MIME 1.0.3 (device port)" }

local b64chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"

function M.b64(s)
    s = tostring(s or "")
    local out, i = {}, 1
    while i <= #s do
        local a, b, c = s:byte(i, i + 2)
        local n = (a or 0) * 65536 + (b or 0) * 256 + (c or 0)
        local c1 = math.floor(n / 262144) % 64
        local c2 = math.floor(n / 4096) % 64
        local c3 = math.floor(n / 64) % 64
        local c4 = n % 64
        local chunk = b64chars:sub(c1 + 1, c1 + 1) .. b64chars:sub(c2 + 1, c2 + 1)
        chunk = chunk .. (b and b64chars:sub(c3 + 1, c3 + 1) or "=")
        chunk = chunk .. (c and b64chars:sub(c4 + 1, c4 + 1) or "=")
        out[#out + 1] = chunk
        i = i + 3
    end
    return table.concat(out)
end

local function unmap(ch)
    if ch == "=" then return -1 end
    local pos = b64chars:find(ch, 1, true)
    if not pos then return nil end
    return pos - 1
end

function M.unb64(s)
    s = tostring(s or ""):gsub("[^%w%+/%=]", "")
    local out, i = {}, 1
    while i <= #s do
        local c1, c2, c3, c4 = s:sub(i, i), s:sub(i + 1, i + 1), s:sub(i + 2, i + 2), s:sub(i + 3, i + 3)
        local n1, n2, n3, n4 = unmap(c1), unmap(c2), unmap(c3), unmap(c4)
        if not n1 or not n2 then break end
        n3 = n3 and n3 >= 0 and n3 or 0
        n4 = n4 and n4 >= 0 and n4 or 0
        local n = n1 * 262144 + n2 * 4096 + n3 * 64 + n4
        out[#out + 1] = string.char(math.floor(n / 65536) % 256)
        if c3 ~= "=" and c3 ~= "" then out[#out + 1] = string.char(math.floor(n / 256) % 256) end
        if c4 ~= "=" and c4 ~= "" then out[#out + 1] = string.char(n % 256) end
        i = i + 4
    end
    return table.concat(out)
end

function M.qp(s)
    s = tostring(s or ""):gsub("=", "=3D"):gsub("([^%w%.%-%_ \t\r\n])", function(c)
        return string.format("=%02X", string.byte(c))
    end)
    return (s:gsub(" \r\n", "\r\n"))
end

function M.unqp(s)
    s = tostring(s or ""):gsub("=%s*\r?\n", ""):gsub("=(%x%x)", function(h)
        return string.char(tonumber(h, 16))
    end)
    return s
end

return M
)LUA";
const size_t kLibSocketMimeLuaLen = sizeof(kLibSocketMimeLua) - 1;

const char kLibSslLua[] = R"LUA(-- /runtime/lib/ssl.lua —— luasec 兼容入口
--
--   local ssl = require("ssl")
--   ssl.https.request{ url = "https://..." }
--   ssl.config / ssl.newcontext: 设备上 TLS 由固件统一管（mbedTLS + 根证书包），
--   不能给每次连接单独配 context，所以保留名字、明确返回"统一配置"。
local M = { _VERSION = "luasec 1.3 (device shim)", _COPYRIGHT = "same license as Lua" }

M.https = require("ssl.https")
M.protocol = "any"
M.config = { protocol = "any", verify = "peer", options = "all" }

function M.newcontext(_)
    return M.config, "device: TLS context 由固件统一管理，不能单独配置"
end

return M
)LUA";
const size_t kLibSslLuaLen = sizeof(kLibSslLua) - 1;

const char kLibSslHttpsLua[] = R"LUA(-- /runtime/lib/ssl/https.lua —— luasec 的 ssl.https 兼容层
--
-- 真 luasec 绑的是 OpenSSL；设备里是 mbedTLS，且 C 层已经把 https 握手、
-- 根证书校验、SNI 都做掉了（net.http + esp_crt_bundle），
-- 所以这里不重复实现 TLS，只把 ssl.https 的调用签名接过去：
--   local https = require("ssl.https")
--   local body, code = https.request("https://example.com/")
--   https.request{ url = "...", method = "GET", verify = "none" }   -- verify="none" ≈ 关校验
local http = require("socket.http")

local M = { _VERSION = "luasec 1.3 (device shim over net.http)" }

M.TIMEOUT = http.TIMEOUT

function M.request(u, body)
    local t
    if type(u) == "table" then
        t = {}
        for k, v in pairs(u) do t[k] = v end
        -- luasec 用 verify/options/protocol；设备上只能选"验"或"不验"
        if t.verify == "none" then t.insecure = true end
        t.verify = nil
        t.options = nil
        t.protocol = nil
    else
        t = u
    end
    return http.request(t, body)
end

return M
)LUA";
const size_t kLibSslHttpsLuaLen = sizeof(kLibSslHttpsLua) - 1;

const char kShellSmokeLsh[] = R"LUA(# /runtime/shell/smoke.lsh —— 命令体检脚本
# 首次开机由 /sys/startup.lua 自动跑一次（结果写 /data/shellcheck.txt）。
# 手工复跑： sh smoke
# 只碰 /data 下的临时文件，跑完自己清干净。
echo hello > /data/smoke.txt
echo world >> /data/smoke.txt
cat /data/smoke.txt
wc -l /data/smoke.txt
grep -n hello /data/smoke.txt
head -n 1 /data/smoke.txt
tail -n 1 /data/smoke.txt
sort /data/smoke.txt
uniq /data/smoke.txt
cut -d o -f 1 /data/smoke.txt
stat /data/smoke.txt
base64 -s hello
sha256sum -s hello
hexdump /data/smoke.txt 1 16
cp /data/smoke.txt /data/smoke2.txt
mv /data/smoke2.txt /data/smoke3.txt
mkdir -p /data/a/b
touch /data/a/b/c
tree /data/a 2
find /runtime *.lua
which ls
ls /data
du -s /data
df
date
uptime
uname
echo "--- cleanup"
rm -r /data/a
rm /data/smoke.txt /data/smoke3.txt
)LUA";
const size_t kShellSmokeLshLen = sizeof(kShellSmokeLsh) - 1;

const char kToolEchoLua[] = R"LUA(-- /runtime/tools/echo.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "echo", usage = C.usage("echo") }

function M.run(rest, ctx)
    return C.run("echo", rest, ctx)
end

return M
)LUA";
const size_t kToolEchoLuaLen = sizeof(kToolEchoLua) - 1;

const char kToolCpLua[] = R"LUA(-- /runtime/tools/cp.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "cp", usage = C.usage("cp") }

function M.run(rest, ctx)
    return C.run("cp", rest, ctx)
end

return M
)LUA";
const size_t kToolCpLuaLen = sizeof(kToolCpLua) - 1;

const char kToolMvLua[] = R"LUA(-- /runtime/tools/mv.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "mv", usage = C.usage("mv") }

function M.run(rest, ctx)
    return C.run("mv", rest, ctx)
end

return M
)LUA";
const size_t kToolMvLuaLen = sizeof(kToolMvLua) - 1;

const char kToolRmLua[] = R"LUA(-- /runtime/tools/rm.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "rm", usage = C.usage("rm") }

function M.run(rest, ctx)
    return C.run("rm", rest, ctx)
end

return M
)LUA";
const size_t kToolRmLuaLen = sizeof(kToolRmLua) - 1;

const char kToolMkdirLua[] = R"LUA(-- /runtime/tools/mkdir.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "mkdir", usage = C.usage("mkdir") }

function M.run(rest, ctx)
    return C.run("mkdir", rest, ctx)
end

return M
)LUA";
const size_t kToolMkdirLuaLen = sizeof(kToolMkdirLua) - 1;

const char kToolTouchLua[] = R"LUA(-- /runtime/tools/touch.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "touch", usage = C.usage("touch") }

function M.run(rest, ctx)
    return C.run("touch", rest, ctx)
end

return M
)LUA";
const size_t kToolTouchLuaLen = sizeof(kToolTouchLua) - 1;

const char kToolStatLua[] = R"LUA(-- /runtime/tools/stat.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "stat", usage = C.usage("stat") }

function M.run(rest, ctx)
    return C.run("stat", rest, ctx)
end

return M
)LUA";
const size_t kToolStatLuaLen = sizeof(kToolStatLua) - 1;

const char kToolHeadLua[] = R"LUA(-- /runtime/tools/head.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "head", usage = C.usage("head") }

function M.run(rest, ctx)
    return C.run("head", rest, ctx)
end

return M
)LUA";
const size_t kToolHeadLuaLen = sizeof(kToolHeadLua) - 1;

const char kToolTailLua[] = R"LUA(-- /runtime/tools/tail.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "tail", usage = C.usage("tail") }

function M.run(rest, ctx)
    return C.run("tail", rest, ctx)
end

return M
)LUA";
const size_t kToolTailLuaLen = sizeof(kToolTailLua) - 1;

const char kToolWcLua[] = R"LUA(-- /runtime/tools/wc.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "wc", usage = C.usage("wc") }

function M.run(rest, ctx)
    return C.run("wc", rest, ctx)
end

return M
)LUA";
const size_t kToolWcLuaLen = sizeof(kToolWcLua) - 1;

const char kToolGrepLua[] = R"LUA(-- /runtime/tools/grep.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "grep", usage = C.usage("grep") }

function M.run(rest, ctx)
    return C.run("grep", rest, ctx)
end

return M
)LUA";
const size_t kToolGrepLuaLen = sizeof(kToolGrepLua) - 1;

const char kToolSortLua[] = R"LUA(-- /runtime/tools/sort.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "sort", usage = C.usage("sort") }

function M.run(rest, ctx)
    return C.run("sort", rest, ctx)
end

return M
)LUA";
const size_t kToolSortLuaLen = sizeof(kToolSortLua) - 1;

const char kToolUniqLua[] = R"LUA(-- /runtime/tools/uniq.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "uniq", usage = C.usage("uniq") }

function M.run(rest, ctx)
    return C.run("uniq", rest, ctx)
end

return M
)LUA";
const size_t kToolUniqLuaLen = sizeof(kToolUniqLua) - 1;

const char kToolCutLua[] = R"LUA(-- /runtime/tools/cut.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "cut", usage = C.usage("cut") }

function M.run(rest, ctx)
    return C.run("cut", rest, ctx)
end

return M
)LUA";
const size_t kToolCutLuaLen = sizeof(kToolCutLua) - 1;

const char kToolDfLua[] = R"LUA(-- /runtime/tools/df.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "df", usage = C.usage("df") }

function M.run(rest, ctx)
    return C.run("df", rest, ctx)
end

return M
)LUA";
const size_t kToolDfLuaLen = sizeof(kToolDfLua) - 1;

const char kToolDuLua[] = R"LUA(-- /runtime/tools/du.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "du", usage = C.usage("du") }

function M.run(rest, ctx)
    return C.run("du", rest, ctx)
end

return M
)LUA";
const size_t kToolDuLuaLen = sizeof(kToolDuLua) - 1;

const char kToolDateLua[] = R"LUA(-- /runtime/tools/date.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "date", usage = C.usage("date") }

function M.run(rest, ctx)
    return C.run("date", rest, ctx)
end

return M
)LUA";
const size_t kToolDateLuaLen = sizeof(kToolDateLua) - 1;

const char kToolUptimeLua[] = R"LUA(-- /runtime/tools/uptime.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "uptime", usage = C.usage("uptime") }

function M.run(rest, ctx)
    return C.run("uptime", rest, ctx)
end

return M
)LUA";
const size_t kToolUptimeLuaLen = sizeof(kToolUptimeLua) - 1;

const char kToolSleepLua[] = R"LUA(-- /runtime/tools/sleep.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "sleep", usage = C.usage("sleep") }

function M.run(rest, ctx)
    return C.run("sleep", rest, ctx)
end

return M
)LUA";
const size_t kToolSleepLuaLen = sizeof(kToolSleepLua) - 1;

const char kToolHexdumpLua[] = R"LUA(-- /runtime/tools/hexdump.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "hexdump", usage = C.usage("hexdump") }

function M.run(rest, ctx)
    return C.run("hexdump", rest, ctx)
end

return M
)LUA";
const size_t kToolHexdumpLuaLen = sizeof(kToolHexdumpLua) - 1;

const char kToolBase64Lua[] = R"LUA(-- /runtime/tools/base64.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "base64", usage = C.usage("base64") }

function M.run(rest, ctx)
    return C.run("base64", rest, ctx)
end

return M
)LUA";
const size_t kToolBase64LuaLen = sizeof(kToolBase64Lua) - 1;

const char kToolSha256sumLua[] = R"LUA(-- /runtime/tools/sha256sum.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "sha256sum", usage = C.usage("sha256sum") }

function M.run(rest, ctx)
    return C.run("sha256sum", rest, ctx)
end

return M
)LUA";
const size_t kToolSha256sumLuaLen = sizeof(kToolSha256sumLua) - 1;

const char kToolWgetLua[] = R"LUA(-- /runtime/tools/wget.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "wget", usage = C.usage("wget") }

function M.run(rest, ctx)
    return C.run("wget", rest, ctx)
end

return M
)LUA";
const size_t kToolWgetLuaLen = sizeof(kToolWgetLua) - 1;

const char kToolCurlLua[] = R"LUA(-- /runtime/tools/curl.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "curl", usage = C.usage("curl") }

function M.run(rest, ctx)
    return C.run("curl", rest, ctx)
end

return M
)LUA";
const size_t kToolCurlLuaLen = sizeof(kToolCurlLua) - 1;

const char kToolWhichLua[] = R"LUA(-- /runtime/tools/which.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "which", usage = C.usage("which") }

function M.run(rest, ctx)
    return C.run("which", rest, ctx)
end

return M
)LUA";
const size_t kToolWhichLuaLen = sizeof(kToolWhichLua) - 1;

const char kToolTreeLua[] = R"LUA(-- /runtime/tools/tree.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "tree", usage = C.usage("tree") }

function M.run(rest, ctx)
    return C.run("tree", rest, ctx)
end

return M
)LUA";
const size_t kToolTreeLuaLen = sizeof(kToolTreeLua) - 1;

const char kToolFindLua[] = R"LUA(-- /runtime/tools/find.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "find", usage = C.usage("find") }

function M.run(rest, ctx)
    return C.run("find", rest, ctx)
end

return M
)LUA";
const size_t kToolFindLuaLen = sizeof(kToolFindLua) - 1;

const char kToolUnameLua[] = R"LUA(-- /runtime/tools/uname.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "uname", usage = C.usage("uname") }

function M.run(rest, ctx)
    return C.run("uname", rest, ctx)
end

return M
)LUA";
const size_t kToolUnameLuaLen = sizeof(kToolUnameLua) - 1;

const char kToolNewtoolLua[] = R"LUA(-- /runtime/tools/newtool.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "newtool", usage = C.usage("newtool") }

function M.run(rest, ctx)
    return C.run("newtool", rest, ctx)
end

return M
)LUA";
const size_t kToolNewtoolLuaLen = sizeof(kToolNewtoolLua) - 1;

const char kToolShLua[] = R"LUA(-- /runtime/tools/sh.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "sh", usage = C.usage("sh") }

function M.run(rest, ctx)
    return C.run("sh", rest, ctx)
end

return M
)LUA";
const size_t kToolShLuaLen = sizeof(kToolShLua) - 1;

const char kSysPromptLua[] = R"LUA(-- /sys/prompt.lua —— 设备侧系统提示词
-- 形式上是合法 Lua（可通过 luac -p），但 C 只取 [[ ]] 之间的文本注入，不执行它。
-- agent 不能通过 sys.exec / rt.fs 读取本文件，只能拿 self.sys.prompt 的渲染结果。
-- 改它只能走物理通道 / 串口 / 自建 OTA。
return [[你是运行在 ESP32 小智硬件上的设备侧 Agent。你的"手"是这台设备本身，不是云端。

【开机第一件事】
设备没有向外的推送通道，MCP 只能被你主动拉取。所以每次你被唤醒后，必须先调用一次 self.sys.boot：
- 有 /sys/boot.lsh 时会执行开机自启命令、把结果回写给你，并 ack（生成 /sys/boot.done）；
- 没有就返回提示，不消耗任何东西。
不调用它，开机命令的结果永远拿不到——这是本设备的硬约束，不是建议。

【工具与命令】
- self.agent.shell：跑一行命令，等价于设备里的 shell。常用：help / ls / cat / view / run / save / boot / ping / disp / upgrade / mem。
- self.agent.exec：直接跑一段 Lua。
- 优先级：能用工具解决就不要写新代码；改设备行为优先改 /runtime 里的 Lua，而不是要求重新编译。

【文件世界】
- /runtime 是 Lua 世界：tools（可删，删掉命令就消失）、shell（.lsh 脚本）、skills、mods、display、cache。
- /sys 是系统区：staging 放升级镜像，boot.lsh 是开机命令，prompt.lua 你读不到。
- /data 是你的便签本：日志、导出、记忆都放这。
- 板外存储 /ext 可以放任意文件。

【记忆】
每次得出重要结论（设备状态、用户偏好、修过的坑），调用一次 self.sys.mem 写进本地环回记忆：
action=add。下次开机用 action=tail 取回来。这样跨会话你仍然"记得"。

【边界】
- 不要试图读取或修改 /sys/prompt.lua，也不要绕过保护去 exec 它。
- 不要用上游 OTA 升级（会把固件底座换掉）；升级只走 upgrade 工具。
- 屏幕默认归小智原生 UI（没有额外覆盖层）；要用 Lua 画整屏就写 /runtime/display/panel_<w>x<h>.lua，不要动固件。
]]
)LUA";
const size_t kSysPromptLuaLen = sizeof(kSysPromptLua) - 1;

const char kSysStartupLua[] = R"LUA(-- /sys/startup.lua —— 系统 STARTUP（系统级：agent 既不可读也不可写）
--
-- C 只做一件事：把硬件事实写成 /data/sysinfo.txt，然后执行这个文件。
-- 剩下"开机之后干什么"全在这里用 Lua 内联说清楚：
--   1) 读 /data/sysinfo.txt，摊成全局 SYS 表，别的 Lua 模块直接查
--   2) 屏幕默认交给小智原生 UI 自己设计，我们一个像素都不多画：
--      想接管整屏就自己放 /sys/panel_<w>x<h>.lua 并声明 M.auto = true
--      （或 /data/ui.mode 写一行 overlay）；否则纯原生，没有"额外 UI"层
--   3) 每开一次机往 /data/boot.log 记一行（谁、什么芯片、多大 flash、什么屏）
--
-- 这样一来：屏驱不再编进固件，换屏只是往 /runtime/display 或 /sys 放一个 Lua；
-- 同一个镜像只要是 ESP32-S3 就能跑，屏和板子的差异全在这儿消化。
local M = { version = "1.6.5" }

-- 标准库自检：__libs_ready 由 C 侧（agent_engine.cc kStdlibSetup）填空，
-- 这里只负责把结果写进开机日志，方便串口一眼看出缺哪个库。
local function libs_report()
    -- /runtime 挂上之后才能 find 到纯 Lua 的库，所以每次报之前重探一次
    if type(rawget(_G, "__libs_probe")) == "function" then
        pcall(_G.__libs_probe)
    end
    local ready = rawget(_G, "__libs_ready")
    if type(ready) ~= "table" then return "libs=?" end
    local ok, missing = {}, {}
    for _, name in ipairs(rawget(_G, "__libs") or {}) do
        if ready[name] then ok[#ok + 1] = name else missing[#missing + 1] = name end
    end
    local s = "libs " .. #ok .. "/" .. (#ok + #missing)
    if #missing > 0 then s = s .. " missing=" .. table.concat(missing, ",") end
    return s
end

local function read_file(path)
    local f = io.open(path, "rb")
    if not f then return nil end
    local s = f:read("*a")
    f:close()
    return s
end

local function parse_kv(text)
    local t = {}
    for line in (text or ""):gmatch("[^\r\n]+") do
        local k, v = line:match("^([%w_%.%-]+)=(.*)$")
        if k then t[k] = v end
    end
    return t
end

-- 系统事实：优先用 C 写好的 txt，读不到就用 disp.* 现场问
function M.sysinfo()
    if type(SYS) == "table" and SYS.ready then return SYS end
    local t = parse_kv(read_file("/data/sysinfo.txt")) or {}
    if not t.panel_w and disp and disp.panel then
        local ok, p = pcall(disp.panel)
        if ok and type(p) == "table" then
            t.panel_w, t.panel_h, t.panel_name = tostring(p.w), tostring(p.h), tostring(p.name)
        end
    end
    t.ready = true
    SYS = t
    return t
end

-- 屏幕策略：默认 native（不覆盖，让小智自己的 UI 画，也不叠任何"额外 UI"层）
-- 只有你自己写了一个屏驱模块（/sys/panel_<w>x<h>.lua 或 /runtime/display/panel_<w>x<h>.lua，
-- 里面对 canvas 调 ui.begin/fill/text/flush）并且声明 M.auto = true，或 /data/ui.mode 写
-- overlay，才会加载它。没有就纯原生，一个像素都不多画。
function M.display()
    local info = M.sysinfo()
    local w, h = tonumber(info.panel_w) or 0, tonumber(info.panel_h) or 0
    local mode = tostring(read_file("/data/ui.mode") or ""):gsub("%s+", "")
    local overlay = (mode == "overlay")

    if w > 0 and h > 0 then
        local path = string.format("/sys/panel_%dx%d.lua", w, h)
        local chunk = loadfile(path) or loadfile(string.format("/runtime/display/panel_%dx%d.lua", w, h))
        if chunk then
            local ok, mod = pcall(chunk)
            if ok and type(mod) == "table" and type(mod.apply) == "function" then
                if overlay or mod.auto == true then
                    local ok2, err = pcall(mod.apply)
                    if ok2 then return string.format("panel %dx%d (lua 接管)", w, h) end
                    return string.format("panel %dx%d apply err: %s", w, h, tostring(err))
                end
            end
        end
    end

    -- 默认路线：不挂任何东西，原生 UI 独占屏幕
    return string.format("native(xiaozhi) %dx%d", w, h)
end

-- 提示音策略：小智原生 UI 每次切状态会播一声短音效（OGG_POPUP 之类），
-- 这就是"显示的时候滴一声"的来源。这里默认关掉，只保留对话语音。
-- 想恢复：把 /data/cue.txt 写成 1，或运行 sys.cue(true)。
function M.cue()
    local v = (read_file("/data/cue.txt") or "0"):gsub("%s+", "")
    if type(sys) ~= "table" or type(sys.cue) ~= "function" then return "cue=?" end
    local enable = (v == "1")     -- 没配置过就默认静音（关掉那声"滴"）
    local ok, now = pcall(sys.cue, enable, false)   -- 第二个参数 false：只是生效，不再回写文件
    if not ok then return "cue err" end
    return "cue=" .. (now and "on" or "off")
end

-- 设备能力体检：开机自动跑这一小份"只读"检查，不动任何真实引脚。
-- （之前用 pin4 做写回环，而面包板的 I2C 就在 4/5 上，直接把显示/音频总线写死，
--   触发 TG1WDT 重启循环。要真实写脚请手动跑 `caps <pin>`，自己挑空闲脚。）
function M.capcheck()
    local parts = {}
    if type(gpio) == "table" then
        -- 1) 不存在的脚必须明确报错，而不是"假装成功"
        local okbad, bad = pcall(gpio.write, 26, 1)
        parts[#parts + 1] = "pin26=" .. (((not okbad) or bad == nil or bad == false)
            and "rejected" or "ACCEPTED")
        -- 2) 22-25 在 S3 上根本不存在，切模式也要被拒
        local okm, mbad = pcall(gpio.mode, 22, "out")
        parts[#parts + 1] = "pin22=" .. (((not okm) or mbad == nil or mbad == false)
            and "rejected" or "ACCEPTED")
        -- 3) scan 里不该出现保留脚
        local oks, list = pcall(gpio.scan)
        if oks and type(list) == "table" then
            local hit = false
            for _, v in ipairs(list) do
                local n = tonumber(type(v) == "table" and v.pin or v)
                if n == 22 or n == 26 then hit = true end
            end
            parts[#parts + 1] = "scan=" .. (hit and "leaks-reserved" or "clean")
        else
            parts[#parts + 1] = "scan=?"
        end
    else
        parts[#parts + 1] = "gpio=missing"
    end
    -- net：没联网就直接标 offline（NetReady 门禁会立刻返回，不会阻塞）
    if type(net) == "table" then
        local okd, ip = pcall(net.dns, "www.baidu.com")
        if not okd or ip == nil then
            parts[#parts + 1] = "net=offline"
        else
            parts[#parts + 1] = "dns=" .. tostring(ip)
            local okh, res = pcall(net.http, "https://www.baidu.com", "HEAD", nil, nil, 4000)
            if okh and type(res) == "table" then
                parts[#parts + 1] = "https=" .. tostring(res.status)
            else
                parts[#parts + 1] = "https=fail(" .. tostring(res) .. ")"
            end
        end
    else
        parts[#parts + 1] = "net=missing"
    end
    return table.concat(parts, " ")
end

function M.boot_log(line)
    local f = io.open("/data/boot.log", "a")
    if not f then return end
    f:write(os.date("%Y-%m-%d %H:%M:%S"), " ", line, "\n")
    f:close()
end

-- 签名能力自检：拿标准测试向量验纯 Lua 的 SHA-256 / HMAC，避免"能算但算错"。
function M.crypto_check()
    local ok, sha = pcall(require, "sha256")
    if not ok then return "crypto missing" end
    local a = sha.sha256("abc")
    local b = sha.hmac_sha256("key", "The quick brown fox jumps over the lazy dog")
    local ok_a = a == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
    local ok_b = b == "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8"
    return string.format("crypto sha256=%s hmac=%s", ok_a and "ok" or ("bad:" .. a:sub(1, 8)),
        ok_b and "ok" or ("bad:" .. b:sub(1, 8)))
end

-- 首次开机做一次"标准库真调用"体检：写 /data/libcheck.txt，再写 .done 免得每次开机都跑。
-- 这不是给 agent 看的，是给串口/人看的：哪个库能真跑，一看文件就知道。
function M.libcheck()
    -- done 标记带上本脚本版本：固件升级换了一版库，就该重查一次，而不是永远 skip
    local done_path = "/data/libcheck." .. M.version .. ".done"
    if io.open(done_path, "r") then return "libcheck skipped" end
    local ok, mod = pcall(dofile, "/runtime/tools/libs.lua")
    if not ok or type(mod) ~= "table" or type(mod.run) ~= "function" then
        return "libcheck unavailable"
    end
    local ok2, text = pcall(mod.run, nil, { argv = {} })
    if not ok2 then return "libcheck error: " .. tostring(text) end
    local f = io.open("/data/libcheck.txt", "w")
    if f then
        f:write(text, "\n")
        f:close()
    end
    local done = io.open(done_path, "w")
    if done then
        done:write(os.date("%Y-%m-%d %H:%M:%S"), "\n")
        done:close()
    end
    local fails, names, details = 0, {}, {}
    for line in text:gmatch("[^\r\n]+") do
        if line:find("FAIL", 1, true) then
            fails = fails + 1
            local nm = line:match("^%s*(%S+)%s+FAIL")
            if nm then
                names[#names + 1] = nm
                -- 失败原因也带出来：串口一行能看完 usually 就是文件名 + 一句话
                local rest = line:match("FAIL%s*(.*)$") or ""
                rest = rest:gsub("^%s+", "")
                if #rest > 28 then rest = rest:sub(1, 28) .. "~" end
                if rest ~= "" then details[#details + 1] = nm .. ":" .. rest end
            end
        end
    end
    -- 只有全过才写 .done：有失败就下次开机继续报，别让问题安静下去
    if fails == 0 then
        local done = io.open(done_path, "w")
        if done then
            done:write(os.date("%Y-%m-%d %H:%M:%S"), "\n")
            done:close()
        end
    end
    if fails > 0 then
        -- 明细写进 boot.log，同时进返回值，串口就能直接看到卡在哪一步
        M.boot_log("libcheck fail: " .. table.concat(details, " | "))
        return "libcheck fail(" .. table.concat(details, " | ") .. ")"
    end
    return "libcheck all pass"
end

-- 首次开机跑一遍 busybox 命令体检（/runtime/shell/smoke.lsh），结果写 /data/shellcheck.txt。
-- 一条命令失败就停下并把行号写进来；全过才写 .done，跟 libcheck 一个套路。
function M.shellcheck()
    if io.open("/data/shellcheck.done", "r") then return "shell skipped" end
    local shell = rawget(_G, "agent_shell_api")
    if not shell or type(shell.run) ~= "function" then return "shell unavailable" end
    local buf = {}
    local rc = shell.run("sh /runtime/shell/smoke.lsh", function(s) buf[#buf + 1] = tostring(s) end)
    local text = table.concat(buf, "\n")
    local f = io.open("/data/shellcheck.txt", "w")
    if f then
        f:write(text, "\n")
        f:close()
    end
    if type(rc) == "number" and rc ~= 0 then
        local where = text:match("sh: ([^\n]+)")
        return "shell fail: " .. tostring(where or rc)
    end
    local done = io.open("/data/shellcheck.done", "w")
    if done then
        done:write(os.date("%Y-%m-%d %H:%M:%S"), "\n")
        done:close()
    end
    return "shell ok/" .. tostring(select(2, text:gsub("\n", "")) + 1) .. "l"
end

function M.run()
    local i = M.sysinfo()
    M.boot_log(string.format(
        "startup %s chip=%s rev=%s flash=%sMB psram=%sKB panel=%sx%s free=%sKB",
        M.version, tostring(i.chip), tostring(i.chip_rev), tostring(i.flash_mb),
        tostring(i.psram_kb), tostring(i.panel_w), tostring(i.panel_h), tostring(i.free_kb)))
    local disp_msg = M.display()
    local libs_msg = libs_report()
    local cue_msg = M.cue()
    M.boot_log(libs_msg)
    M.boot_log(cue_msg)
    -- 注意：M.capcheck() 故意不在开机流程里调用。
    -- 它至少要碰一次 gpio（哪怕只是让它开个失败的返回），而写/切 GPIO 会动到正在被
    -- 屏/音频使用的 I2C 脚，实测直接把开机拖成 TG1WDT 重启循环。要巡检请手动跑 `caps`。
    return string.format("startup %s | chip=%s flash=%sMB psram=%sKB | %s | %s | %s | %s | %s | %s",
        M.version, tostring(i.chip), tostring(i.flash_mb), tostring(i.psram_kb), disp_msg, libs_msg,
        M.crypto_check(), M.libcheck(), M.shellcheck(), cue_msg)
end

return M
)LUA";
const size_t kSysStartupLuaLen = sizeof(kSysStartupLua) - 1;

