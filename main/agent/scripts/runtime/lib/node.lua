-- /runtime/lib/node.lua —— 设备互联的 Lua 封装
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
