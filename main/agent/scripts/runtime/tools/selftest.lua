-- rt.mounted 在有些版本叫 rt.fs.mounted，这里做个薄适配，别让自检自己挂掉
local function mounted(p)
    local f = rt.mounted or (rt.fs and rt.fs.mounted)
    if not f then
        local okd = rt.fs and rt.fs.exists and rt.fs.exists(p)
        return okd and p or nil
    end
    local ok, v = pcall(f, p)
    if ok then return v end
    return nil
end
-- /runtime/tools/selftest.lua —— 上板自检：一次把底座过一遍，结果打到串口
-- 由 C 在首次启动时执行（CONFIG_AGENT_SELFTEST_ENABLE），之后可手动 `selftest` 再跑。
local out = {}
local function add(ok, name, detail)
    out[#out + 1] = string.format("[%s] %s%s", ok and "ok" or "FAIL", name,
        detail and (" :: " .. tostring(detail)) or "")
end

-- 1) 分区挂载
add(mounted("/runtime"), "/runtime mounted")
add(mounted("/sys"), "/sys mounted")
add(mounted("/data"), "/data mounted")

-- 2) 面板
local okp, panel = pcall(disp.panel)
add(okp, "disp.panel", okp and string.format("%dx%d %s", panel.w, panel.h, tostring(panel.name)) or panel)

-- 3) 运行时脚本能不能读
add(rt.fs.exists("/runtime/shell.lua"), "shell.lua seeded")
add(rt.fs.exists("/runtime/tools/ping.lua"), "ping.lua seeded")
add(rt.fs.exists("/runtime/tools/install.lua"), "install.lua seeded")

-- 4) sys.exec：执行一个小 chunk
local oke, r = pcall(sys.exec, "/runtime/tools/ping.lua")
add(oke, "sys.exec(ping.lua)", oke and type(r) or r)

-- 5) 屏幕：只验事实 + canvas 画一帧（不再有布局覆盖层）
if disp and disp.panel then
    local oks, sz = pcall(ui.size)
    add(oks, "ui.size", oks and string.format("%dx%d", sz.width, sz.height) or sz)
    local okc, r = pcall(function()
        ui.begin()
        ui.fill(0x0000)
        ui.rect(0, 0, 8, 8, 0xFFFF)
        ui.flush()
        ui.finish()
        return "canvas ok"
    end)
    add(okc, "ui.begin/fill/rect/flush/finish", okc and r or r)
else
    add(false, "disp.panel", "no display bindings")
end

-- 6) 声音：一声短哔
if audio then
    local oks, frames = pcall(audio.tone, 880, 120)
    add(oks, "audio.tone(880,120)", oks and frames or frames)
    local _, info = pcall(audio.info)
    if info then add(true, "audio.info", string.format("%dHz %dch vol=%d", info.rate, info.channels, info.volume)) end
else
    add(false, "audio.*", "no audio bindings")
end

-- 7) 环回记忆
local memfn = (rt and rt.mem_add) or _G.__agent_mem_note or function() return "no mem binding" end
local okm, mres = pcall(memfn, "selftest ran")
add(okm, "mem", mres)

return table.concat(out, "\n")