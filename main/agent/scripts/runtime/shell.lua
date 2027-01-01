-- /runtime/shell.lua —— v2 调度器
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
