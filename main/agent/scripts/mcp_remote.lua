-- mcp_remote.lua —— 把远端 MCP 服务端（电脑侧能力）挂成本机工具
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
