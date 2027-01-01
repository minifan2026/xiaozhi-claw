-- /runtime/tools/gpio.lua  v1
-- GPIO / ADC 命令行入口。能力来自 C 侧的 gpio 库：
--   gpio.mode(pin, "out"|"in"|"in_pullup") / gpio.write(pin, 0|1)
--   gpio.read(pin) / gpio.toggle(pin) / gpio.pulse(pin, us) / gpio.scan() / gpio.adc(ch)
local M = { name = "gpio", usage = "gpio scan | read <pin> | high <pin> | low <pin> | toggle <pin> | pulse <pin> [us] | adc <ch> | blink <pin> [n]" }

local function pin_of(s)
    local n = tonumber(s)
    if not n then return nil end
    if n < 0 or n > 48 then return nil end
    return math.floor(n)
end

local function scan()
    local ok, res = pcall(gpio.scan)
    if not ok or type(res) ~= "table" or type(res.levels) ~= "table" then
        return "gpio.scan failed: " .. tostring(res)
    end
    local pins = {}
    for k, _ in pairs(res.levels) do pins[#pins + 1] = tonumber(k) end
    table.sort(pins)
    local out = { string.format("gpio scan: %d readable pins (level)", #pins) }
    local line = {}
    for i, p in ipairs(pins) do
        line[#line + 1] = string.format("%d=%d", p, res.levels[tostring(p)])
        if #line >= 6 then
            out[#out + 1] = "  " .. table.concat(line, "  ")
            line = {}
        end
    end
    if #line > 0 then out[#out + 1] = "  " .. table.concat(line, "  ") end
    return table.concat(out, "\n")
end

function M.run(rest, ctx)
    local a = ctx.argv or {}
    local sub = a[1]
    if not sub then return "usage: " .. M.usage end

    if sub == "scan" then return scan() end

    if sub == "adc" then
        local ch = tonumber(a[2])
        if not ch then return "usage: gpio adc <channel>  (0-9 = ADC1, 10-17 -> unit2 传 8+)" end
        local ok, v = pcall(gpio.adc, math.floor(ch))
        if not ok then return "adc failed: " .. tostring(v) end
        return string.format("adc ch%d raw=%d", math.floor(ch), v)
    end

    local pin = pin_of(a[2])
    if not pin then return "usage: " .. M.usage end

    if sub == "read" then
        local ok, v = pcall(gpio.read, pin)
        if not ok then return "read failed: " .. tostring(v) end
        return string.format("gpio %d level=%d", pin, v)
    end

    if sub == "high" or sub == "low" or sub == "toggle" or sub == "pulse" or sub == "blink" then
        gpio.mode(pin, "out")
    end

    if sub == "high" then
        gpio.write(pin, 1)
        return string.format("gpio %d -> HIGH", pin)
    elseif sub == "low" then
        gpio.write(pin, 0)
        return string.format("gpio %d -> LOW", pin)
    elseif sub == "toggle" then
        local ok, v = pcall(gpio.toggle, pin)
        if not ok then return "toggle failed: " .. tostring(v) end
        return string.format("gpio %d -> %s", pin, v == 1 and "HIGH" or "LOW")
    elseif sub == "pulse" then
        local us = tonumber(a[3]) or 20000
        gpio.pulse(pin, math.floor(us))
        return string.format("gpio %d pulse %dus", pin, math.floor(us))
    elseif sub == "blink" then
        local n = tonumber(a[3]) or 3
        if n > 20 then n = 20 end
        for i = 1, n do
            gpio.write(pin, 1)
            if sys.delay then sys.delay(200) end
            gpio.write(pin, 0)
            if sys.delay then sys.delay(200) end
        end
        return string.format("gpio %d blink x%d done", pin, n)
    end

    return "usage: " .. M.usage
end

return M
