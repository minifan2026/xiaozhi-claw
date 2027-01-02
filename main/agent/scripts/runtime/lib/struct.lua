-- /runtime/lib/struct.lua —— struct 兼容层（落在 Lua 5.4 的 string.pack 上）
--
-- 原版 struct 是 Roberto 写的纯 Lua 实现，格式串和 string.pack 基本一致
-- （b/B/h/H/i/I/l/L/f/d/c<n>/x/z/s<n> ...），所以设备上不必再背一份实现，
-- 直接转给 5.4 的 string.pack/unpack，行为与官方版对齐，还更快。
--
--   struct.pack(fmt, ...)           -> packed [, next_offset]
--   struct.packinto(fmt, off, ...)  -> packed [, 写入后的 offset]
--   struct.unpack(fmt, s[, offset]) -> v1, v2, ..., next_offset
--   struct.size(fmt)                -> 字节数
local M = { _VERSION = "struct 1.0 (device shim over string.pack)" }

local unpack = table.unpack or unpack

function M.pack(fmt, ...)
    -- 注意：不能靠"第一个参数是不是数字"来判断 offset —— 那样
    -- struct.pack(">I2", 0x1234) 里的 0x1234 会被当成偏移吞掉。
    -- 官方 struct 本来也只有 pack(fmt, ...)，这里保持同样的签名。
    local n = select("#", ...)
    local data = string.pack(fmt, ...)
    return data, 1 + #data
end

function M.packinto(fmt, offset, ...)
    -- 需要往已有缓冲里写某一段时用这个（显式给偏移，不再猜）
    local off = math.floor(offset)
    local data = string.pack(fmt, ...)
    return data, off + #data
end

function M.unpack(fmt, s, init)
    local base = init and math.floor(init) or 1
    local res = table.pack(string.unpack(fmt, s, base))
    res[res.n + 1] = res[res.n]          -- 最后一个返回值变成新的 offset
    res.n = res.n + 1
    return unpack(res, 1, res.n)
end

function M.size(fmt)
    local ok, n = pcall(string.packsize, fmt)
    if ok then return n end
    -- 含 z / s 这类变长字段时没有固定大小，按官方语义返回 nil
    return nil
end

return M
