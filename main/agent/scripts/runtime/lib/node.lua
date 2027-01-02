-- /runtime/lib/node.lua —— 设备互联的 Lua 封装
--
-- 底层是 C 的 net.discover / net.node_call（UDP 一行文本协议，见 agent/agent_node.h）。
-- 这里只负责：拼帧、带密钥、把 "OK ..." / "ERR ..." 翻译成值和错误。
local M = {}

local CONF = "/data/node.conf"
local DEFAULT_PORT = 8899

-- 密钥来源优先级：/data/node.key > node.conf 里的 key= > 默认 xiaozhi
function M.key()
    local ok, data = pcall(fs.read, "/data/node.key")
    if ok and type(data) == "string" then
        local k = data:gsub("%s+$", "")
        if k ~= "" then return k end
    end
    local ok2, conf = pcall(fs.read, CONF)
    if ok2 and type(conf) == "string" then
        local k = conf:match("key=([^\r\n]+)")
        if k and k ~= "" then return (k:gsub("%s+$", "")) end
    end
    return "xiaozhi"
end

function M.frame(op, ...)
    local parts = { "XZ1", M.key(), op }
    for _, v in ipairs({ ... }) do parts[#parts + 1] = tostring(v) end
    return table.concat(parts, " ")
end

-- "1.2.3.4" 或 "1.2.3.4:8899"
local function split_ip(target)
    local ip, port = target:match("^([%d%.]+):(%d+)$")
    if ip then return ip, tonumber(port) end
    return target, DEFAULT_PORT
end

function M.call(target, op, ...)
    local ip, port = split_ip(target)
    local ok, res = pcall(net.node_call, ip, M.frame(op, ...), port, 1500)
    if not ok then return nil, tostring(res) end
    if res == nil then return nil, "timeout（对方没上电 / 不在同一网段 / 没开节点模式）" end
    if res:sub(1, 3) == "ERR" then return nil, res end
    return (res:gsub("^OK%s*", ""))
end

-- 广播发现：返回 { {name=,ip=,port=,chip=}, ... }
function M.discover(timeout_ms)
    local ok, list = pcall(net.discover, timeout_ms or 2500)
    if not ok or type(list) ~= "table" then return {} end
    return list
end

-- 把本机切成节点：写 /data/node.conf，下次开机 StartIfEnabled() 会起 UDP 服务
function M.serve(enable, port, key)
    local mode = enable and "on" or "off"
    local lines = { "mode=" .. mode, "port=" .. tostring(port or DEFAULT_PORT) }
    if key and key ~= "" then lines[#lines + 1] = "key=" .. key end
    local ok, err = pcall(fs.write, CONF, table.concat(lines, "\n") .. "\n")
    if not ok then return nil, tostring(err) end
    return "mode=" .. mode .. "（重启后生效）"
end

return M
