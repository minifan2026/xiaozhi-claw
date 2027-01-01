-- /runtime/lib/ssl.lua —— luasec 兼容入口
--
--   local ssl = require("ssl")
--   ssl.https.request{ url = "https://..." }
--   ssl.config / ssl.newcontext: 设备上 TLS 由固件统一管（mbedTLS + 根证书包），
--   不能给每次连接单独配 context，所以保留名字、明确返回"统一配置"。
local M = { _VERSION = "luasec 1.3 (device shim)", _COPYRIGHT = "same license as Lua" }

M.https = require("ssl.https")
M.protocol = "any"
M.config = { protocol = "any", verify = "peer", options = "all" }

function M.newcontext(_)
    return M.config, "device: TLS context 由固件统一管理，不能单独配置"
end

return M
