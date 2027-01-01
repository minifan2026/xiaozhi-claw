-- /runtime/lib/struct.lua —— struct 兼容层（落在 Lua 5.4 的 string.pack 上）
--
-- 原版 struct 是 Roberto 写的纯 Lua 实现，格式串和 string.pack 基本一致
-- （b/B/h/H/i/I/l/L/f/d/c<n>/x/z/s<n> ...），所以设备上不必再背一份实现，
-- 直接转给 5.4 的 string.pack/unpack，行为与官方版对齐，还更快。
--
--   struct.pack(fmt, ...)          -> packed [, next_offset]
--   struct.pack(fmt, offset, ...)   -> 从 offset 起覆盖
--   struct.unpack(fmt, s[, offset]) -> v1, v2, ..., next_offset
--   struct.size(fmt)                -> 字节数
local M = { _VERSION = "struct 1.0 (device shim over string.pack)" }

local unpack = table.unpack or unpack

local function is_number(v)
    return type(v) == "number"
end

function M.pack(fmt, ...)
    local args = table.pack(...)
    local off = 1
    if args.n > 0 and is_number(args[1]) then
        off = math.floor(args[1])
        args = table.pack(select(2, ...))
    end
    local n = args.n
    local data = string.pack(fmt, unpack(args, 1, n))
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
