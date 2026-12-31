-- agent_core.lua —— 设备侧 Agent 运行时（可热更新）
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
