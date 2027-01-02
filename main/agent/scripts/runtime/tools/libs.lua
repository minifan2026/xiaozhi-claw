-- /runtime/tools/libs.lua  v1
-- 标准库体检：逐个跑一小段真实调用，而不是只看 require 成不成功。
local M = { name = "libs", usage = "libs [name]" }

local checks = {}
local function check(name, fn)
    checks[#checks + 1] = { name = name, fn = fn }
end

check("base", function()
    local ok = select("#", 1, 2, 3) == 3 and rawget(_G, "_G") ~= nil
    local ok2 = type(pcall(error, "x")) == "boolean" and tostring(123) == "123"
    return ok and ok2, "select/rawget/pcall/tostring"
end)
check("string", function()
    local s = string.format("%s-%d-%.2f", "a", 7, 1.5)
    local g = string.gsub("abcabc", "b", "B")
    return s == "a-7-1.50" and g == "aBcaBc", s .. " " .. g
end)
check("string.pack", function()
    local ok, packed = pcall(string.pack, "<i4I2", 1, 2)
    local back = ok and { string.unpack("<i4I2", packed) } or {}
    return ok and back[1] == 1 and back[2] == 2, "pack/unpack"
end)
check("table", function()
    local t = { 3, 1, 2 }
    table.sort(t)
    table.insert(t, 4)
    return table.concat(t, ",") == "1,2,3,4", table.concat(t, ",")
end)
check("math", function()
    local ok = math.max(1, 2) == 2 and math.floor(1.9) == 1 and math.tointeger(3.0) == 3
    return ok and math.maxinteger > 0, "maxinteger=" .. tostring(math.maxinteger)
end)
check("coroutine", function()
    local co = coroutine.create(function(a)
        local b = coroutine.yield(a + 1)
        return b * 2
    end)
    local ok1, v1 = coroutine.resume(co, 10)
    local ok2, v2 = coroutine.resume(co, 5)
    return ok1 and v1 == 11 and ok2 and v2 == 10, "yield/return " .. tostring(v1) .. "/" .. tostring(v2)
end)
check("utf8", function()
    local s = "\u{4e2d}\u{6587}"
    return utf8.len(s) == 2 and utf8.codepoint("\u{4e2d}") == 0x4e2d, "len=" .. tostring(utf8.len(s))
end)
check("io", function()
    local path = "/data/.libcheck.tmp"
    local f = io.open(path, "w")
    if not f then return false, "open(w) failed" end
    f:write("ok")
    f:close()
    local r = io.open(path, "r")
    local body = r and r:read("*a") or nil
    if r then r:close() end
    os.remove(path)
    return body == "ok", "write/read " .. tostring(body)
end)
check("os", function()
    local t = os.date("%Y")
    local d = os.time()
    local el = os.clock()
    return t ~= nil and d > 0 and el >= 0, "date=" .. tostring(t)
end)
check("package", function()
    return type(package.path) == "string" and package.path:find("/runtime/lib", 1, true) ~= nil,
        package.path
end)
check("debug", function()
    local ok, info = pcall(debug.getinfo, 1, "S")
    return ok and type(info) == "table", ok and info.short_src or "?"
end)

-- ---- 扩展库（原生 C + 纯 Lua 移植层）----
check("lpeg", function()
    local lpeg = require("lpeg")
    local m = lpeg.match(lpeg.C(lpeg.R("az") ^ 1), "abc123")
    return m == "abc", tostring(m)
end)
check("zlib", function()
    local zlib = require("zlib")
    local packed = zlib.compress("hello hello hello hello")
    local back = zlib.uncompress(packed)
    local crc = zlib.crc32("123456789")
    return back == "hello hello hello hello" and crc == 0xCBF43926,
        string.format("%d->%d crc=%08x", 23, #packed, crc)
end)
check("json", function()
    local j = require("json")
    local s = j.encode({ a = 1 })
    local t = j.decode(s)
    return type(s) == "string" and type(t) == "table" and t.a == 1, s
end)
check("dkjson", function()
    local dk = require("dkjson")
    local s = dk.encode({ 1, 2, 3 })
    local v = dk.decode(s)
    return s == "[1,2,3]" and v[3] == 3, s
end)
check("struct", function()
    local struct = require("struct")
    local packed, nextpos = struct.pack(">I2", 0x1234)
    local a, b = struct.unpack(">I2", packed)
    return a == 0x1234 and nextpos == 3 and b == 3, string.format("%02x/%d", string.byte(packed), nextpos)
end)
check("lfs", function()
    local lfs = require("lfs")
    local a = lfs.attributes("/data")
    local n = 0
    for _ in lfs.dir("/data") do n = n + 1 end
    return a ~= nil and a.mode == "directory" and n >= 2, "mode=" .. tostring(a and a.mode) .. " entries=" .. n
end)
check("socket", function()
    local socket = require("socket")
    local url = require("socket.url")
    local http = require("socket.http")
    local ltn12 = require("socket.ltn12")
    local u = url.parse("https://example.com:8443/a?b=1")
    return type(socket.gettime()) == "number" and u.host == "example.com" and u.port == "8443"
        and type(http.request) == "function" and type(ltn12.pump) == "table",
        (u.scheme or "?") .. "://" .. tostring(u.host) .. ":" .. tostring(u.port)
end)
check("ssl", function()
    local ssl = require("ssl")
    return type(ssl.https) == "table" and type(ssl.https.request) == "function", ssl._VERSION
end)
check("re", function()
    local re = require("re")
    -- 注意两点：re.match(subject, pattern) 无捕获时返回结束位置，取子串用 re.find；re 语法里不要用 ^ 锚点
    local i, e = re.find("abc123", "[a-z]+")
    return i == 1 and e == 3, tostring(i) .. "," .. tostring(e)
end)

function M.run(rest, ctx)
    local only = (ctx.argv and ctx.argv[1]) or nil
    local lines, bad = {}, 0
    for _, c in ipairs(checks) do
        if not only or c.name == only then
            -- 开机自检会走这里：打印一行，卡住时串口上最后一行就是凶手
            if print then print("[libcheck] " .. tostring(c.name)) end
            local ok, res, detail = pcall(c.fn)
            local pass = ok and res
            if not pass then bad = bad + 1 end
            lines[#lines + 1] = string.format("  %-12s %s  %s", c.name, pass and "OK  " or "FAIL",
                tostring(detail or (ok and "" or res)))
        end
    end
    if #lines == 0 then return "unknown lib: " .. tostring(only) end
    table.insert(lines, 1, "lua stdlib check (" .. tostring(_VERSION) .. ")")
    lines[#lines + 1] = string.format("--- %d fail", bad)
    return table.concat(lines, "\n")
end

return M
