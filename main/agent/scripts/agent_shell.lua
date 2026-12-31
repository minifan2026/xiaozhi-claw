-- agent_shell.lua —— 设备侧 agent shell（可热更新）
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
