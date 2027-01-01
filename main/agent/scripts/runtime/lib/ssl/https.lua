-- /runtime/lib/ssl/https.lua —— luasec 的 ssl.https 兼容层
--
-- 真 luasec 绑的是 OpenSSL；设备里是 mbedTLS，且 C 层已经把 https 握手、
-- 根证书校验、SNI 都做掉了（net.http + esp_crt_bundle），
-- 所以这里不重复实现 TLS，只把 ssl.https 的调用签名接过去：
--   local https = require("ssl.https")
--   local body, code = https.request("https://example.com/")
--   https.request{ url = "...", method = "GET", verify = "none" }   -- verify="none" ≈ 关校验
local http = require("socket.http")

local M = { _VERSION = "luasec 1.3 (device shim over net.http)" }

M.TIMEOUT = http.TIMEOUT

function M.request(u, body)
    local t
    if type(u) == "table" then
        t = {}
        for k, v in pairs(u) do t[k] = v end
        -- luasec 用 verify/options/protocol；设备上只能选"验"或"不验"
        if t.verify == "none" then t.insecure = true end
        t.verify = nil
        t.options = nil
        t.protocol = nil
    else
        t = u
    end
    return http.request(t, body)
end

return M
