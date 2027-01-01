-- /runtime/lib/socket.lua —— LuaSocket 兼容入口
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
