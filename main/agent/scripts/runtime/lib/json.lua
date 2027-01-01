-- /runtime/lib/json.lua —— require("json") 的兼容入口
--
-- 设备上全局本来就有原生 json.encode/json.decode（cJSON），
-- 但很多 Lua 代码习惯 require("json")（cjson 风格）或 require("dkjson")。
-- 这里把两条路都对上：require("json") / require("cjson") 都拿到 cjson 风格的表，
-- 真正需要 dkjson 的特性（null、indent、更宽的数值处理）时 require("dkjson")。
local M = {}

local function native()
    return rawget(_G, "json")
end

function M.encode(v)
    local j = native()
    if j and j.encode then return j.encode(v) end
    local ok, dk = pcall(require, "dkjson")
    if not ok then error("json.encode: 没有可用的编码器", 2) end
    return dk.encode(v)
end

function M.decode(s)
    local j = native()
    if j and j.decode then return j.decode(s) end
    local ok, dk = pcall(require, "dkjson")
    if not ok then error("json.decode: 没有可用的解码器", 2) end
    local v = dk.decode(s)
    return v
end

M.null = require("dkjson").null

return M
