-- /runtime/lib/socket/mime.lua —— base64 / quoted-printable（纯 Lua）
local M = { _VERSION = "MIME 1.0.3 (device port)" }

local b64chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"

function M.b64(s)
    s = tostring(s or "")
    local out, i = {}, 1
    while i <= #s do
        local a, b, c = s:byte(i, i + 2)
        local n = (a or 0) * 65536 + (b or 0) * 256 + (c or 0)
        local c1 = math.floor(n / 262144) % 64
        local c2 = math.floor(n / 4096) % 64
        local c3 = math.floor(n / 64) % 64
        local c4 = n % 64
        local chunk = b64chars:sub(c1 + 1, c1 + 1) .. b64chars:sub(c2 + 1, c2 + 1)
        chunk = chunk .. (b and b64chars:sub(c3 + 1, c3 + 1) or "=")
        chunk = chunk .. (c and b64chars:sub(c4 + 1, c4 + 1) or "=")
        out[#out + 1] = chunk
        i = i + 3
    end
    return table.concat(out)
end

local function unmap(ch)
    if ch == "=" then return -1 end
    local pos = b64chars:find(ch, 1, true)
    if not pos then return nil end
    return pos - 1
end

function M.unb64(s)
    s = tostring(s or ""):gsub("[^%w%+/%=]", "")
    local out, i = {}, 1
    while i <= #s do
        local c1, c2, c3, c4 = s:sub(i, i), s:sub(i + 1, i + 1), s:sub(i + 2, i + 2), s:sub(i + 3, i + 3)
        local n1, n2, n3, n4 = unmap(c1), unmap(c2), unmap(c3), unmap(c4)
        if not n1 or not n2 then break end
        n3 = n3 and n3 >= 0 and n3 or 0
        n4 = n4 and n4 >= 0 and n4 or 0
        local n = n1 * 262144 + n2 * 4096 + n3 * 64 + n4
        out[#out + 1] = string.char(math.floor(n / 65536) % 256)
        if c3 ~= "=" and c3 ~= "" then out[#out + 1] = string.char(math.floor(n / 256) % 256) end
        if c4 ~= "=" and c4 ~= "" then out[#out + 1] = string.char(n % 256) end
        i = i + 4
    end
    return table.concat(out)
end

function M.qp(s)
    s = tostring(s or ""):gsub("=", "=3D"):gsub("([^%w%.%-%_ \t\r\n])", function(c)
        return string.format("=%02X", string.byte(c))
    end)
    return (s:gsub(" \r\n", "\r\n"))
end

function M.unqp(s)
    s = tostring(s or ""):gsub("=%s*\r?\n", ""):gsub("=(%x%x)", function(h)
        return string.char(tonumber(h, 16))
    end)
    return s
end

return M
