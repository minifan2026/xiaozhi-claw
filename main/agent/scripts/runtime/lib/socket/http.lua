-- /runtime/lib/socket/http.lua —— LuaSocket 的 socket.http 兼容层（落在原生 net.http 上）
--
-- 真·LuaSocket 需要裸 TCP + 自己的 HTTP 状态机；设备上没有这东西，
-- 但固件里已经有 C 层的 esp_http_client（带 https / 自动重定向 / 根证书校验），
-- 所以这里把同一套调用签名映射过去。行为差异只有两处，都写在这里：
--   1) 不支持 keep-alive/长连接（每次 request 一个新的连接）；
--   2) 代理（HTTP_PROXY / proxy 参数）不生效，设备没有代理栈。
--
--   local http = require("socket.http")
--   local body, code, headers = http.request("http://example.com/")
--   http.request{ url = "...", method = "POST", source = ltn12.source.string(body),
--                 headers = { ["Content-Type"] = "application/json" }, sink = ltn12.sink.table(t) }
local url = require("socket.url")
local ltn12 = require("socket.ltn12")

local M = { _VERSION = "socket.http 3.1 (device port over net.http)", TIMEOUT = 30 }

local function read_source(src)
    if type(src) == "string" then return src end
    if type(src) == "table" then return table.concat(src) end
    if type(src) == "function" then
        local buf = {}
        while true do
            local chunk, err = src()
            if chunk == nil then
                if err then return nil, err end
                break
            end
            buf[#buf + 1] = tostring(chunk)
        end
        return table.concat(buf)
    end
    return nil
end

-- 两种调用都收：http.request(url[, body]) 与 http.request{...}
function M.request(u, body)
    if not net or not net.http then return nil, "net.http 未编译进固件" end

    local t
    if type(u) == "table" then
        t = u
    else
        t = { url = u }
        if body ~= nil then t.source = body; t.method = t.method or "POST" end
    end

    local target = t.url
    if not target and t.host then
        target = url.build(t)
    end
    if not target then return nil, "socket.http: 缺少 url" end

    local payload
    if t.source ~= nil then
        local ok, err = read_source(t.source)
        if not ok then return nil, err end
        payload = ok
    end
    local method = t.method or (payload and "POST") or "GET"

    local res, err = net.http({
        url = target,
        method = string.upper(method),
        body = payload or "",
        headers = t.headers,
        timeout = math.max(1000, math.floor((t.timeout or M.TIMEOUT) * 1000)),
        insecure = t.insecure,
    })
    if not res then return nil, err end

    local code = res.status
    local headers = t.headers_out or {}
    if res.tls then headers["x-tls"] = "1" end

    if t.sink then
        ltn12.pump.all(ltn12.source.string(res.body or ""), t.sink)
        return 1, code, headers
    end
    return res.body or "", code, headers
end

return M
