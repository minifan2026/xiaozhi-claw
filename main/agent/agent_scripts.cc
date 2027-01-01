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

const char kDisplayAdapterLua[] = R"LUA(-- /runtime/display/adapter.lua —— 屏幕适配（换屏只改这里，不重编译）
--
-- C 层只给事实：disp.panel() → { w, h, depth, color, rot, touch, name }
-- 这里给布局：字体、状态栏、表情位、文字区、三键样式、刷新上限。
-- 未知尺寸时用 fallback，保证换屏后至少能显示，不至于白屏。
local M = { version = "1.0.0" }

local layouts = {
    ["320x240"] = {
        font = "montserrat_14", status_h = 20, fps = 20,
        emote = { x = 110, y = 40, size = 100 },
        text = { x = 8, y = 150, w = 304, h = 80, lines = 4 },
        buttons = {
            inc = { x = 8, y = 210, w = 96, h = 28, label = "上" },
            confirm = { x = 112, y = 210, w = 96, h = 28, label = "确定" },
            dec = { x = 216, y = 210, w = 96, h = 28, label = "下" },
        },
    },
    ["240x240"] = {
        font = "montserrat_14", status_h = 18, fps = 20,
        emote = { x = 70, y = 30, size = 100 },
        text = { x = 6, y = 140, w = 228, h = 60, lines = 3 },
        buttons = {
            inc = { x = 6, y = 206, w = 72, h = 26, label = "上" },
            confirm = { x = 84, y = 206, w = 72, h = 26, label = "确定" },
            dec = { x = 162, y = 206, w = 72, h = 26, label = "下" },
        },
    },
    ["128x64"] = {
        font = "montserrat_10", status_h = 12, fps = 10,
        emote = { x = 44, y = 8, size = 40 },
        text = { x = 2, y = 26, w = 124, h = 30, lines = 2 },
        buttons = {
            inc = { x = 0, y = 52, w = 40, h = 12, label = "上" },
            confirm = { x = 44, y = 52, w = 40, h = 12, label = "确定" },
            dec = { x = 88, y = 52, w = 40, h = 12, label = "下" },
        },
    },
}

local function fallback(w, h)
    local top = math.floor(h * 0.18)
    local bh = math.max(20, math.floor(h * 0.12))
    local bw = math.floor((w - 16) / 3)
    return {
        font = (w >= 300) and "montserrat_14" or "montserrat_10",
        status_h = math.max(12, top),
        fps = (w * h > 60000) and 20 or 10,
        emote = { x = math.floor((w - math.min(w, h) * 0.4) / 2), y = top + 4,
                  size = math.floor(math.min(w, h) * 0.4) },
        text = { x = 4, y = math.floor(h * 0.62), w = w - 8,
                 h = math.floor(h * 0.26), lines = (h > 200) and 4 or 2 },
        buttons = {
            inc = { x = 8, y = h - bh - 4, w = bw, h = bh, label = "上" },
            confirm = { x = 8 + bw + 4, y = h - bh - 4, w = bw, h = bh, label = "确定" },
            dec = { x = 8 + (bw + 4) * 2, y = h - bh - 4, w = bw, h = bh, label = "下" },
        },
    }
end

-- 按面板事实挑布局
function M.for_panel(panel)
    if type(panel) ~= "table" then panel = { w = 320, h = 240 } end
    local key = tostring(panel.w) .. "x" .. tostring(panel.h)
    local l = layouts[key]
    if l then
        l.panel = panel
        l.key = key
        return l
    end
    local f = fallback(panel.w or 320, panel.h or 240)
    f.panel = panel
    f.key = key .. "(fallback)"
    return f
end

-- 当前生效布局：读面板 → 选 → 挂到 UI
function M.apply()
    if not disp or not disp.panel then return nil, "disp.panel 未编译进固件" end
    local panel = disp.panel()
    local layout = M.for_panel(panel)
    if ui and ui.mount then
        local ok, err = pcall(ui.mount, layout)
        if not ok then return nil, tostring(err) end
    end
    return layout
end

return M
)LUA";
const size_t kDisplayAdapterLuaLen = sizeof(kDisplayAdapterLua) - 1;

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

const char kToolDispLua[] = R"LUA(-- /runtime/tools/disp.lua —— 看/切屏幕适配模块
local M = { name = "disp", usage = "disp [panel|apply|layouts]" }
local ADAPTER = "/runtime/display/adapter.lua"

local function load_adapter()
    local ok, mod = pcall(sys.exec, ADAPTER)
    if not ok then return nil, tostring(mod) end
    if type(mod) ~= "table" then return nil, "adapter.lua 必须 return table" end
    return mod
end

function M.run(rest, ctx)
    local sub = ctx.argv[1] or "show"

    if sub == "panel" then
        if not disp or not disp.panel then return "disp.panel 未编译进固件" end
        local p = disp.panel()
        local keys = {}
        for k in pairs(p) do keys[#keys + 1] = k end
        table.sort(keys)
        local out = {}
        for _, k in ipairs(keys) do out[#out + 1] = string.format("  %-8s %s", k, tostring(p[k])) end
        return "panel:\n" .. table.concat(out, "\n")
    end

    local adapter, err = load_adapter()
    if not adapter then return "disp: " .. tostring(err) end

    if sub == "apply" then
        local ok, layout = pcall(adapter.apply)
        if not ok then return "apply failed: " .. tostring(layout) end
        if not layout then return "apply failed: 没有 disp.panel / ui.mount 绑定" end
        ctx.out("applied layout " .. tostring(layout.key) .. " (fps " .. tostring(layout.fps) .. ")")
        return 0
    end

    if sub == "off" then
        if ui and ui.unmount then
            pcall(ui.unmount)
            return "layout unmounted，回到原生界面"
        end
        return "ui.unmount 未编译进固件"
    end

    if sub == "layouts" then
        -- adapter 内部表不导出，这里按已知事实试探常见分辨率
        local out = {}
        for _, wh in ipairs({ {320, 240}, {240, 240}, {128, 64}, {480, 320} }) do
            local l = adapter.for_panel({ w = wh[1], h = wh[2] })
            out[#out + 1] = string.format("%4dx%-4d -> %s  font=%s fps=%s", wh[1], wh[2],
                tostring(l.key), tostring(l.font), tostring(l.fps))
        end
        return table.concat(out, "\n")
    end

    -- show
    local p = (disp and disp.panel) and disp.panel() or { w = 320, h = 240, name = "unknown" }
    local l = adapter.for_panel(p)
    return string.format("panel %dx%d (%s) -> layout %s, adapter v%s",
        p.w, p.h, tostring(p.name), tostring(l.key), tostring(adapter.version))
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

-- 5) 屏幕适配 + 布局挂载
local oka, applied = pcall(function()
    local adapter = sys.exec("/runtime/display/adapter.lua")
    return adapter.apply()
end)
add(oka and applied ~= nil, "adapter.apply -> ui.mount", oka and (applied and applied.key) or applied)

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

function M.run(rest, ctx)
    local only = (ctx.argv and ctx.argv[1]) or nil
    local lines, bad = {}, 0
    for _, c in ipairs(checks) do
        if not only or c.name == only then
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
- 屏幕适配改动落在 /runtime/display/adapter.lua，不要动固件。
]]
)LUA";
const size_t kSysPromptLuaLen = sizeof(kSysPromptLua) - 1;

const char kSysStartupLua[] = R"LUA(-- /sys/startup.lua —— 系统 STARTUP（系统级：agent 既不可读也不可写）
--
-- C 只做一件事：把硬件事实写成 /data/sysinfo.txt，然后执行这个文件。
-- 剩下"开机之后干什么"全在这里用 Lua 内联说清楚：
--   1) 读 /data/sysinfo.txt，摊成全局 SYS 表，别的 Lua 模块直接查
--   2) 屏幕默认交给小智原生 UI 自己设计，我们只在显式要求时接管：
--      - /data/ui.mode 里写一行 overlay
--      - 或 /sys/panel_<w>x<h>.lua 里声明 M.auto = true
--   3) 每开一次机往 /data/boot.log 记一行（谁、什么芯片、多大 flash、什么屏）
--
-- 这样一来：屏驱不再编进固件，换屏只是往 /runtime/display 或 /sys 放一个 Lua；
-- 同一个镜像只要是 ESP32-S3 就能跑，屏和板子的差异全在这儿消化。
local M = { version = "1.3.0" }

-- 标准库自检：__libs_ready 由 C 侧（agent_engine.cc kStdlibSetup）填空，
-- 这里只负责把结果写进开机日志，方便串口一眼看出缺哪个库。
local function libs_report()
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

-- 屏幕策略：默认 native（不覆盖，让小智自己的 UI 画）
-- 显式 overlay（/data/ui.mode = overlay）或 panel 模块声明 auto 时，才加载接管脚本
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

    if overlay then
        local ok, adapter = pcall(dofile, "/runtime/display/adapter.lua")
        if ok and type(adapter) == "table" and type(adapter.apply) == "function" then
            local ok2, err = pcall(adapter.apply)
            if ok2 then return "adapter(overlay)" end
            return "adapter err: " .. tostring(err)
        end
        return "overlay: 没有可用显示模块"
    end

    -- 默认路线：不挂任何布局，原生 UI 独占屏幕
    return string.format("native(xiaozhi) %dx%d", w, h)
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
    if io.open("/data/libcheck.v3.done", "r") then return "libcheck skipped" end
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
    local done = io.open("/data/libcheck.v3.done", "w")
    if done then
        done:write(os.date("%Y-%m-%d %H:%M:%S"), "\n")
        done:close()
    end
    local fails, names = 0, {}
    for line in text:gmatch("[^\r\n]+") do
        if line:find("FAIL", 1, true) then
            fails = fails + 1
            local nm = line:match("^%s*(%S+)%s+FAIL")
            if nm then names[#names + 1] = nm end
        end
    end
    -- 只有全过才写 .done：有失败就下次开机继续报，别让问题安静下去
    if fails == 0 then
        local done = io.open("/data/libcheck.v3.done", "w")
        if done then
            done:write(os.date("%Y-%m-%d %H:%M:%S"), "\n")
            done:close()
        end
    end
    return string.format("libcheck %s%s", fails == 0 and "all pass" or "fail",
        fails > 0 and ("(" .. table.concat(names, ",") .. ")") or "")
end

function M.run()
    local i = M.sysinfo()
    M.boot_log(string.format(
        "startup %s chip=%s rev=%s flash=%sMB psram=%sKB panel=%sx%s free=%sKB",
        M.version, tostring(i.chip), tostring(i.chip_rev), tostring(i.flash_mb),
        tostring(i.psram_kb), tostring(i.panel_w), tostring(i.panel_h), tostring(i.free_kb)))
    local disp_msg = M.display()
    local libs_msg = libs_report()
    M.boot_log(libs_msg)
    return string.format("startup %s | chip=%s flash=%sMB psram=%sKB | %s | %s | %s | %s",
        M.version, tostring(i.chip), tostring(i.flash_mb), tostring(i.psram_kb), disp_msg, libs_msg,
        M.crypto_check(), M.libcheck())
end

return M
)LUA";
const size_t kSysStartupLuaLen = sizeof(kSysStartupLua) - 1;

