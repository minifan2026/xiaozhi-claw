-- /runtime/lib/pcmcp.lua —— 带签名的小智 -> PC MCP 客户端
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
