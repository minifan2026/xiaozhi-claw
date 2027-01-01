-- /runtime/lib/socket/url.lua —— LuaSocket 的 URL 解析/构造（纯 Lua，无依赖）
local M = { _VERSION = "socket.url 3.0 (device port)" }

function M.escape(s)
    return (tostring(s):gsub("([^%w%.%-%_~])", function(c)
        return string.format("%%%02X", string.byte(c))
    end))
end

function M.unescape(s)
    return (tostring(s):gsub("%%(%x%x)", function(h)
        return string.char(tonumber(h, 16))
    end))
end

function M.parse(u, default)
    if type(u) ~= "string" then return nil, "url must be a string" end
    default = default or {}
    local t = {}
    local rest = u
    local scheme, after = rest:match("^([%w%+%-%.]+)://(.*)$")
    if scheme then
        t.scheme = scheme:lower()
        rest = after
    elseif rest:match("^//") then
        rest = rest:sub(3)
    end

    -- authority / path
    local authority, path = rest:match("^([^/%?#]*)(.*)$")
    if authority and authority ~= "" then
        local userinfo, hostport = authority:match("^([^@]*)@(.*)$")
        if userinfo then
            t.user, t.password = userinfo:match("^([^:]*):?(.*)$")
        else
            hostport = authority
        end
        local host, port = hostport:match("^%[([^%]]+)%]:?(%d*)$")   -- IPv6
        if not host then
            host, port = hostport:match("^([^:]*):?(%d*)$")
        end
        t.host = host
        if port and port ~= "" then t.port = port end
    end
    rest = path or ""

    local frag
    rest, frag = rest:match("^([^#]*)#?(.*)$")
    if frag and frag ~= "" then t.fragment = frag end
    local query
    rest, query = rest:match("^([^%?]*)%??(.*)$")
    if query and query ~= "" then t.query = query end
    if rest ~= "" then t.path = rest end

    for k, v in pairs(default) do
        if t[k] == nil then t[k] = v end
    end
    return t
end

function M.build(t)
    local out = {}
    if t.scheme then out[#out + 1] = t.scheme .. "://" end
    if t.user then
        out[#out + 1] = t.user
        if t.password then out[#out + 1] = ":" .. t.password end
        out[#out + 1] = "@"
    end
    if t.host then
        if t.host:find(":", 1, true) then out[#out + 1] = "[" .. t.host .. "]" else out[#out + 1] = t.host end
    end
    if t.port then out[#out + 1] = ":" .. tostring(t.port) end
    out[#out + 1] = t.path or "/"
    if t.query then out[#out + 1] = "?" .. t.query end
    if t.fragment then out[#out + 1] = "#" .. t.fragment end
    return table.concat(out)
end

function M.absolute(base, rel)
    if tostring(rel):match("^%a[%w%+%-%.]*://") then return rel end
    local b = M.parse(base)
    if not b then return rel end
    if tostring(rel):sub(1, 1) == "/" then
        b.path, b.query, b.fragment = nil, nil, nil
        return M.build(b)
    end
    local dir = tostring(b.path or "/"):match("^(.*)/") or ""
    b.path = dir .. "/" .. rel
    return M.build(b)
end

function M.parse_path(p)
    local t = {}
    for k, v in tostring(p):gmatch("([^&=]+)=?([^&]*)") do
        t[M.unescape(k)] = M.unescape(v)
    end
    return t
end

return M
