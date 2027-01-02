-- /runtime/tools/node.lua —— 设备互联命令行
--   node list                     广播找局域网里的节点（0.5 秒一喊，2.5 秒收）
--   node serve on [port] [key]    本机切成节点（写 /data/node.conf，重启生效）
--   node serve off                关掉节点模式
--   node <ip> info
--   node <ip> high|low|read|toggle <pin>
--   node <ip> pulse <pin> [us]
--   node <ip> mode <pin> out|out_od|in|in_pullup|in_pulldown
--   node <ip> adc <ch>
local N = require("node")
local M = { name = "node", usage = "node list | serve on|off [port] [key] | <ip> info|high|low|read|toggle|pulse|mode|adc ..." }

local function list_nodes()
    local nodes = N.discover(2500)
    if #nodes == 0 then
        return "没有发现节点。检查：1) 对方上电并连上同一个 WiFi 2) 对方 /data/node.conf 里写了 mode=on"
    end
    local out = { string.format("发现 %d 个节点：", #nodes) }
    for i, n in ipairs(nodes) do
        out[#out + 1] = string.format("  %d) %s  %s:%s  %s  key=%s", i, tostring(n.name),
            tostring(n.ip), tostring(n.port), tostring(n.chip), N.key_for(n.name))
    end
    return table.concat(out, "\n")
end

function M.run(rest, ctx)
    local a = ctx.argv or {}
    local sub = a[1]
    if not sub then return "usage: " .. M.usage end

    if sub == "list" then return list_nodes() end
    if sub == "serve" then
        local on = (a[2] == "on")
        local port = tonumber(a[3]) or 8899
        local key = a[4]
        local r, err = N.serve(on, port, key)
        if not r then return "serve failed: " .. tostring(err) end
        return r
    end

    local target = sub
    local op = a[2]
    if not op then
        local r, err = N.call(target, "i")
        if not r then return "node " .. target .. ": " .. tostring(err) end
        return r
    end

    local pin = a[3]
    local res, err
    if op == "info" then
        res, err = N.call(target, "i")
    elseif op == "read" then
        res, err = N.call(target, "r", pin)
    elseif op == "high" then
        res, err = N.call(target, "w", pin, 1)
    elseif op == "low" then
        res, err = N.call(target, "w", pin, 0)
    elseif op == "toggle" then
        res, err = N.call(target, "t", pin)
    elseif op == "pulse" then
        res, err = N.call(target, "p", pin, tonumber(a[4]) or 20000)
    elseif op == "mode" then
        res, err = N.call(target, "m", pin, a[4] or "out")
    elseif op == "adc" then
        res, err = N.call(target, "a", pin)
    else
        return "usage: " .. M.usage
    end
    if not res then return "node " .. target .. " " .. op .. ": " .. tostring(err) end
    return string.format("node %s %s %s -> %s", target, op, tostring(pin or ""), res)
end

return M
