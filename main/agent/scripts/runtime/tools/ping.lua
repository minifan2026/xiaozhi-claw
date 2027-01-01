-- /runtime/tools/ping.lua
-- 连通性探测。设备上没有原始 ICMP socket 绑定，所以走 TCP/HTTP 层 RTT，
-- usage 里写清楚，避免以后当成真 ping 用。
local M = { name = "ping", usage = "ping <host>[:port] [count]   (TCP/HTTP RTT)" }

local function now_ms()
    if sys.millis then return sys.millis() end
    return math.floor(os.clock() * 1000)
end

function M.run(rest, ctx)
    local target = ctx.argv[1]
    if not target then return "usage: " .. M.usage end
    local count = tonumber(ctx.argv[2]) or 3
    if count > 20 then count = 20 end

    local url = target
    if not url:match("^https?://") then url = "http://" .. url .. "/" end

    local lines = { "PING " .. url .. " (tcp/http rtt) x" .. count }
    local ok_n, sum, min, max = 0, 0, nil, nil

    for i = 1, count do
        local t0 = now_ms()
        local ok, res = pcall(net.http, "HEAD", url, nil, nil, 4000)
        local dt = now_ms() - t0
        if ok and res then
            ok_n = ok_n + 1
            sum = sum + dt
            min = (min == nil or dt < min) and dt or min
            max = (max == nil or dt > max) and dt or max
            local status = type(res) == "table" and res.status or "?"
            lines[#lines + 1] = string.format("  seq=%d time=%dms status=%s", i, dt, tostring(status))
        else
            lines[#lines + 1] = string.format("  seq=%d timeout/error: %s", i, tostring(res))
        end
    end

    if ok_n > 0 then
        lines[#lines + 1] = string.format("--- %d/%d ok, rtt min/avg/max = %d/%d/%d ms",
            ok_n, count, min, math.floor(sum / ok_n), max)
        return table.concat(lines, "\n")
    end
    lines[#lines + 1] = "--- 0/" .. count .. " ok (host unreachable from device)"
    return table.concat(lines, "\n")
end

return M
