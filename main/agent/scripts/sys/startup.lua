-- /sys/startup.lua —— 系统 STARTUP（系统级：agent 既不可读也不可写）
--
-- C 只做一件事：把硬件事实写成 /data/sysinfo.txt，然后执行这个文件。
-- 剩下"开机之后干什么"全在这里用 Lua 内联说清楚：
--   1) 读 /data/sysinfo.txt，摊成全局 SYS 表，别的 Lua 模块直接查
--   2) 屏幕默认交给小智原生 UI 自己设计，我们只在显式要求时接管：
--      - /data/ui.mode 里写一行 overlay
--      - 或 /sys/panel_<w>x<h>.lua 里声明 M.auto = true
--   3) 每开一次机往 /data/boot.log 记一行（谁、什么芯片、多大 flash、什么屏）
--
-- 这样一来：屏驱不再编进固件，换屏只是往 /runtime/display 或 /sys 放一个 Lua；
-- 同一个镜像只要是 ESP32-S3 就能跑，屏和板子的差异全在这儿消化。
local M = { version = "1.1.0" }

local function read_file(path)
    local f = io.open(path, "rb")
    if not f then return nil end
    local s = f:read("*a")
    f:close()
    return s
end

local function parse_kv(text)
    local t = {}
    for line in (text or ""):gmatch("[^\r\n]+") do
        local k, v = line:match("^([%w_%.%-]+)=(.*)$")
        if k then t[k] = v end
    end
    return t
end

-- 系统事实：优先用 C 写好的 txt，读不到就用 disp.* 现场问
function M.sysinfo()
    if type(SYS) == "table" and SYS.ready then return SYS end
    local t = parse_kv(read_file("/data/sysinfo.txt")) or {}
    if not t.panel_w and disp and disp.panel then
        local ok, p = pcall(disp.panel)
        if ok and type(p) == "table" then
            t.panel_w, t.panel_h, t.panel_name = tostring(p.w), tostring(p.h), tostring(p.name)
        end
    end
    t.ready = true
    SYS = t
    return t
end

-- 屏幕策略：默认 native（不覆盖，让小智自己的 UI 画）
-- 显式 overlay（/data/ui.mode = overlay）或 panel 模块声明 auto 时，才加载接管脚本
function M.display()
    local info = M.sysinfo()
    local w, h = tonumber(info.panel_w) or 0, tonumber(info.panel_h) or 0
    local mode = tostring(read_file("/data/ui.mode") or ""):gsub("%s+", "")
    local overlay = (mode == "overlay")

    if w > 0 and h > 0 then
        local path = string.format("/sys/panel_%dx%d.lua", w, h)
        local chunk = loadfile(path) or loadfile(string.format("/runtime/display/panel_%dx%d.lua", w, h))
        if chunk then
            local ok, mod = pcall(chunk)
            if ok and type(mod) == "table" and type(mod.apply) == "function" then
                if overlay or mod.auto == true then
                    local ok2, err = pcall(mod.apply)
                    if ok2 then return string.format("panel %dx%d (lua 接管)", w, h) end
                    return string.format("panel %dx%d apply err: %s", w, h, tostring(err))
                end
            end
        end
    end

    if overlay then
        local ok, adapter = pcall(dofile, "/runtime/display/adapter.lua")
        if ok and type(adapter) == "table" and type(adapter.apply) == "function" then
            local ok2, err = pcall(adapter.apply)
            if ok2 then return "adapter(overlay)" end
            return "adapter err: " .. tostring(err)
        end
        return "overlay: 没有可用显示模块"
    end

    -- 默认路线：不挂任何布局，原生 UI 独占屏幕
    return string.format("native(xiaozhi) %dx%d", w, h)
end

function M.boot_log(line)
    local f = io.open("/data/boot.log", "a")
    if not f then return end
    f:write(os.date("%Y-%m-%d %H:%M:%S"), " ", line, "\n")
    f:close()
end

function M.run()
    local i = M.sysinfo()
    M.boot_log(string.format(
        "startup %s chip=%s rev=%s flash=%sMB psram=%sKB panel=%sx%s free=%sKB",
        M.version, tostring(i.chip), tostring(i.chip_rev), tostring(i.flash_mb),
        tostring(i.psram_kb), tostring(i.panel_w), tostring(i.panel_h), tostring(i.free_kb)))
    local disp_msg = M.display()
    return string.format("startup %s | chip=%s flash=%sMB psram=%sKB | %s",
        M.version, tostring(i.chip), tostring(i.flash_mb), tostring(i.psram_kb), disp_msg)
end

return M
