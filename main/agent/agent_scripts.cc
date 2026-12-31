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

local M = { version = "0.1.0" }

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

SHELL = commands
return { commands = commands }
)LUA";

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

