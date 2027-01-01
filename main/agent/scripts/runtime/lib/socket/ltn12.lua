-- /runtime/lib/socket/ltn12.lua —— LTN12 过滤器/泵（纯 Lua，够 http.request 用）
local M = { _VERSION = "LTN12 1.0.3 (device port)" }

-- ---------- sources ----------
local source = {}
M.source = source

function source.string(s)
    local done = false
    return function()
        if done then return nil end
        done = true
        return s
    end
end

function source.table(t)
    local i = 0
    return function()
        i = i + 1
        if t[i] == nil then return nil end
        return t[i]
    end
end

function source.empty()
    return function() return nil end
end

function source.error(msg)
    return function() return nil, msg end
end

-- ---------- sinks ----------
local sink = {}
M.sink = sink

function sink.table(t)
    t = t or {}
    return function(chunk, err)
        if chunk then t[#t + 1] = chunk end
        return 1
    end, t
end

function sink.null()
    return function() return 1 end
end

function sink.string()
    local buf = {}
    local f = function(chunk, err)
        if chunk then buf[#buf + 1] = chunk end
        return 1
    end
    return f, function() return table.concat(buf) end
end

function sink.simplify(s)
    return function(chunk, err)
        local ok = s(chunk, err)
        if chunk and ok == nil then return 1 end
        return ok
    end
end

function sink.close(s)
    return function(chunk, err)
        if not chunk and err then
            s(nil, err)
            return nil, err
        end
        return s(chunk, err)
    end
end

-- ---------- filters ----------
local filter = {}
M.filter = filter

function filter.cycle(low, extra, high)
    return function(chunk)
        local ret
        ret, low = low(chunk, extra)
        if high then ret = high(ret, extra) end
        return ret
    end
end

function filter.chain(...)
    local arg = { ... }
    local n = table.maxn and table.maxn(arg) or #arg
    return function(chunk)
        local ret = chunk
        for i = n, 1, -1 do
            ret = arg[i](ret)
        end
        return ret
    end
end

-- ---------- pump ----------
local pump = {}
M.pump = pump

function pump.step(src, snk)
    local chunk, src_err = src()
    local ret, snk_err = snk(chunk, src_err)
    if chunk and ret then return 1 end
    return nil, src_err or snk_err
end

function pump.all(src, snk, step)
    step = step or pump.step
    while true do
        local ret, err = step(src, snk)
        if not ret then
            if err then return nil, err end
            return 1
        end
    end
end

-- ---------- blt ----------
function M.blt(settings)
    local chunk = settings.chunk or 2048
    local src = settings.source
    local snk = settings.sink or sink.null()
    if settings.filter then src = filter.chain(settings.filter)(src) end
    return pump.all(src, snk)
end

return M
