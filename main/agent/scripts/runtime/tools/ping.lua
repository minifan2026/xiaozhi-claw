-- /runtime/tools/ping.lua  v2
-- 连通性探测。设备没有 raw ICMP socket，走 net.probe（lwIP TCP connect RTT）。
-- 端口策略：显式写 :port 就用它；否则依次试 80 / 443 / 53，第一个连通即算通。
local M = { name = "ping", usage = "ping <host>[:port] [count]   (TCP RTT: 80/443/53)" }

local PROBE_PORTS = { 80, 443, 53 }

local function split_hostport(s)
    local host, port = s:match("^([%w%.%-_]+):(%d+)$")
    if host then return host, tonumber(port) end
    host = s:match("^([%w%.%-_]+)") or s
    return host, nil
end

local function probe_once(host, fixed_port)
    if fixed_port then
        local ok, res = pcall(net.probe, host, fixed_port, 2500)
        if not ok then return false, tostring(res), fixed_port end
        local good = type(res) == "table" and res.ok and res.ms and res.ms < 2400
        return good, res, fixed_port
    end
    local last
    for _, p in ipairs(PROBE_PORTS) do
        local ok, res = pcall(net.probe, host, p, 2500)
        if ok and type(res) == "table" and res.ok and res.ms and res.ms < 2400 then
            return true, res, p
        end
        last = ok and res or { ok = false, err = tostring(res) }
    end
    return false, last, fixed_port
end

function M.run(rest, ctx)
    local target = ctx.argv[1]
    if not target then return "usage: " .. M.usage end
    local count = tonumber(ctx.argv[2]) or 3
    if count > 20 then count = 20 end

    local host, port = split_hostport(target)
    local ip = "?"
    local okdns, resolved = pcall(net.dns, host)
    if okdns and type(resolved) == "string" then ip = resolved end

    local lines = { string.format("PING %s (%s) x%d  tcp-rtt", host, ip, count) }
    local ok_n, sum, min, max, used_port = 0, 0, nil, nil, nil

    for i = 1, count do
        local ok, res, p = probe_once(host, port)
        if ok then
            ok_n = ok_n + 1
            used_port = p
            local dt = res.ms
            sum = sum + dt
            min = (min == nil or dt < min) and dt or min
            max = (max == nil or dt > max) and dt or max
            lines[#lines + 1] = string.format("  seq=%d time=%dms port=%d", i, dt, p)
        else
            local why = type(res) == "table" and (res.err or ("port " .. tostring(res.port or "?"))) or tostring(res)
            lines[#lines + 1] = string.format("  seq=%d timeout: %s", i, why)
        end
        if i < count and sys.delay then sys.delay(120) end
    end

    if ok_n > 0 then
        lines[#lines + 1] = string.format("--- %s %d/%d ok, rtt min/avg/max = %d/%d/%d ms (port %s)",
            ip, ok_n, count, min, math.floor(sum / ok_n), max, tostring(used_port))
        return table.concat(lines, "\n")
    end
    lines[#lines + 1] = string.format("--- 0/%d ok (host unreachable from device)", count)
    return table.concat(lines, "\n")
end

return M
