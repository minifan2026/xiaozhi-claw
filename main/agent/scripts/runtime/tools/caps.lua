-- /runtime/tools/caps.lua —— 设备能力巡检（手动跑：caps [pin]）
--
-- 为什么不做成开机自检：写 GPIO 会动到正在被外设使用的脚（比如 I2C 的 SDA/SCL），
-- 开机时跑容易把屏/音频总线搞死。所以改成手动命令，默认避让常见总线脚。
--
-- 检查项：
--   gpio   选一个"大概率空闲"的脚做 写1→读1→写0→读0，再恢复输入
--   pin    无效脚必须被拒绝（S3 的 22-25 / 26-32）
--   net    dns / https 各一次（没联网就报 offline，不当故障）
--   fs     分区余量
local M = { name = "caps", usage = "caps [pin]  巡检 gpio / net / fs；pin 默认 33" }

local function gpio_check(pin)
    local out = {}
    local ok_mode = pcall(gpio.mode, pin, "out")
    if not ok_mode then
        return "gpio=missing（当前固件没有 gpio 绑定）"
    end
    local ok1 = pcall(gpio.write, pin, 1)
    local _, v1 = pcall(gpio.read, pin)
    pcall(gpio.write, pin, 0)
    local _, v0 = pcall(gpio.read, pin)
    pcall(gpio.mode, pin, "in")
    local line = string.format("gpio pin%d write=%s read1=%s read0=%s", pin,
        ok1 and "ok" or "fail", tostring(v1), tostring(v0))
    -- 无效脚必须报错
    local ok_bad, bad = pcall(gpio.write, 26, 1)
    local rejected = (not ok_bad) or bad == nil or bad == false
    out[#out + 1] = line
    out[#out + 1] = "pin26 " .. (rejected and "rejected(ok)" or "ACCEPTED(bug)")
    return table.concat(out, "\n  ")
end

local function net_check()
    if type(net) ~= "table" then return "net=missing（固件没编网络层）" end
    local okd, ip = pcall(net.dns, "www.baidu.com")
    if not okd or ip == nil then
        return "net=offline（" .. tostring(ip) .. "）"
    end
    local okh, res = pcall(net.http, "https://www.baidu.com", "HEAD", nil, nil, 3000)
    local https
    if okh and type(res) == "table" then
        https = "https=" .. tostring(res.status)
    else
        https = "https=fail(" .. tostring(res) .. ")"
    end
    return "dns=" .. tostring(ip) .. "  " .. https
end

local function fs_check()
    if type(sys) ~= "table" or type(sys.filesystem) ~= "function" then return "fs=?" end
    local ok, info = pcall(sys.filesystem)
    if not ok or type(info) ~= "table" then return "fs=?" end
    local parts = {}
    for name, v in pairs(info) do
        if type(v) == "table" and v.total then
            parts[#parts + 1] = string.format("%s %s/%sKB", tostring(name), tostring(v.used),
                tostring(v.total))
        end
    end
    table.sort(parts)
    return table.concat(parts, "  ")
end

function M.run(rest, ctx)
    local pin = tonumber((ctx.argv or {})[1]) or 33
    local lines = {
        "-- caps --",
        "  " .. gpio_check(math.floor(pin)),
        "  " .. net_check(),
        "  " .. fs_check(),
    }
    return table.concat(lines, "\n")
end

return M
