-- /runtime/lib/sha256.lua —— 纯 Lua 5.4 的 SHA-256 / HMAC-SHA256
--
-- 为什么要自己写：设备上没有 OpenSSL，也没有 LuaSec。签名只对几百字节的
-- JSON-RPC 请求体做一次，纯 Lua 完全够用（1KB 大约几十毫秒），换来的是
-- "密钥永不上线"——只把算出来的哈希发出去。
local M = {}

-- 注意：SHA-256 里大量三参异或（S1 = e>>>6 ^ e>>>11 ^ e>>>25），
-- 必须写成变参，否则 Lua 会静默丢掉第三个参数，哈希就全错了。
local function bxor(...)
    local r = 0
    for i = 1, select("#", ...) do
        r = r ~ (select(i, ...))
    end
    return r & 0xffffffff
end
local band = function(a, b) return a & b end
local bor = function(a, b) return a | b end
local bnot = function(a) return (~a) & 0xffffffff end
local shr = function(a, n) return (a >> n) & 0xffffffff end
local shl = function(a, n) return (a << n) & 0xffffffff end
local rotr = function(a, n) return bor(shr(a, n), shl(a, 32 - n)) end
local add = function(a, b) return (a + b) & 0xffffffff end

local K = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
}

local function to_bytes(s)
    local t = { string.byte(s, 1, #s) }
    return t, #s
end

local function pack_block(bytes, i)
    local w = {}
    for j = 0, 15 do
        local a, b, c, d = bytes[i + j * 4], bytes[i + j * 4 + 1], bytes[i + j * 4 + 2], bytes[i + j * 4 + 3]
        w[j + 1] = (a << 24 | b << 16 | c << 8 | d) & 0xffffffff
    end
    for j = 17, 64 do
        local s0 = bxor(rotr(w[j - 15], 7), rotr(w[j - 15], 18), shr(w[j - 15], 3))
        local s1 = bxor(rotr(w[j - 2], 17), rotr(w[j - 2], 19), shr(w[j - 2], 10))
        w[j] = add(add(add(w[j - 16], s0), w[j - 7]), s1)
    end
    return w
end

function M.sha256(msg)
    local bytes, len = to_bytes(msg)
    local bitlen = len * 8
    bytes[len + 1] = 0x80
    for i = len + 2, ((len + 8) // 64 + 1) * 64 do
        bytes[i] = 0
    end
    local total = ((len + 8) // 64 + 1) * 64
    -- 长度字段（大端 64 位）：本实现只处理 < 512MB 的输入，高 32 位恒 0
    bytes[total - 3] = (bitlen >> 24) & 0xff
    bytes[total - 2] = (bitlen >> 16) & 0xff
    bytes[total - 1] = (bitlen >> 8) & 0xff
    bytes[total] = bitlen & 0xff

    local h0, h1, h2, h3 = 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a
    local h4, h5, h6, h7 = 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19

    for i = 1, total, 64 do
        local w = pack_block(bytes, i)
        local a, b, c, d, e, f, g, h = h0, h1, h2, h3, h4, h5, h6, h7
        for j = 1, 64 do
            local S1 = bxor(rotr(e, 6), rotr(e, 11), rotr(e, 25))
            local ch = bxor(band(e, f), band(bnot(e), g))
            local t1 = add(add(add(add(h, S1), ch), K[j]), w[j])
            local S0 = bxor(rotr(a, 2), rotr(a, 13), rotr(a, 22))
            local maj = bxor(band(a, b), band(a, c), band(b, c))
            local t2 = add(S0, maj)
            h, g, f, e, d, c, b, a = g, f, e, add(d, t1), c, b, a, add(t1, t2)
        end
        h0 = add(h0, a); h1 = add(h1, b); h2 = add(h2, c); h3 = add(h3, d)
        h4 = add(h4, e); h5 = add(h5, f); h6 = add(h6, g); h7 = add(h7, h)
    end

    return string.format("%08x%08x%08x%08x%08x%08x%08x%08x", h0, h1, h2, h3, h4, h5, h6, h7)
end

function M.hmac_sha256(key, msg)
    local block = 64
    if #key > block then key = M.sha256(key) end
    key = key .. string.rep("\0", block - #key)
    local ipad, opad = {}, {}
    for i = 1, block do
        local b = key:byte(i)
        ipad[i] = string.char(bxor(b, 0x36))
        opad[i] = string.char(bxor(b, 0x5c))
    end
    local inner = M.sha256(table.concat(ipad) .. msg)
    -- inner 是 hex，需要还原成字节再喂给外层
    local raw = inner:gsub("%x%x", function(cc) return string.char(tonumber(cc, 16)) end)
    return M.sha256(table.concat(opad) .. raw)
end

return M
