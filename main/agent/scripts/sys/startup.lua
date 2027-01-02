-- /sys/startup.lua —— 系统 STARTUP（系统级：agent 既不可读也不可写）
--
-- C 只做一件事：把硬件事实写成 /data/sysinfo.txt，然后执行这个文件。
-- 剩下"开机之后干什么"全在这里用 Lua 内联说清楚：
--   1) 读 /data/sysinfo.txt，摊成全局 SYS 表，别的 Lua 模块直接查
--   2) 屏幕默认交给小智原生 UI 自己设计，我们一个像素都不多画：
--      想接管整屏就自己放 /sys/panel_<w>x<h>.lua 并声明 M.auto = true
--      （或 /data/ui.mode 写一行 overlay）；否则纯原生，没有"额外 UI"层
--   3) 每开一次机往 /data/boot.log 记一行（谁、什么芯片、多大 flash、什么屏）
--
-- 这样一来：屏驱不再编进固件，换屏只是往 /runtime/display 或 /sys 放一个 Lua；
-- 同一个镜像只要是 ESP32-S3 就能跑，屏和板子的差异全在这儿消化。
local M = { version = "1.6.5" }

-- 标准库自检：__libs_ready 由 C 侧（agent_engine.cc kStdlibSetup）填空，
-- 这里只负责把结果写进开机日志，方便串口一眼看出缺哪个库。
local function libs_report()
    -- /runtime 挂上之后才能 find 到纯 Lua 的库，所以每次报之前重探一次
    if type(rawget(_G, "__libs_probe")) == "function" then
        pcall(_G.__libs_probe)
    end
    local ready = rawget(_G, "__libs_ready")
    if type(ready) ~= "table" then return "libs=?" end
    local ok, missing = {}, {}
    for _, name in ipairs(rawget(_G, "__libs") or {}) do
        if ready[name] then ok[#ok + 1] = name else missing[#missing + 1] = name end
    end
    local s = "libs " .. #ok .. "/" .. (#ok + #missing)
    if #missing > 0 then s = s .. " missing=" .. table.concat(missing, ",") end
    return s
end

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

-- 屏幕策略：默认 native（不覆盖，让小智自己的 UI 画，也不叠任何"额外 UI"层）
-- 只有你自己写了一个屏驱模块（/sys/panel_<w>x<h>.lua 或 /runtime/display/panel_<w>x<h>.lua，
-- 里面对 canvas 调 ui.begin/fill/text/flush）并且声明 M.auto = true，或 /data/ui.mode 写
-- overlay，才会加载它。没有就纯原生，一个像素都不多画。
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

    -- 默认路线：不挂任何东西，原生 UI 独占屏幕
    return string.format("native(xiaozhi) %dx%d", w, h)
end

-- 提示音策略：小智原生 UI 每次切状态会播一声短音效（OGG_POPUP 之类），
-- 这就是"显示的时候滴一声"的来源。这里默认关掉，只保留对话语音。
-- 想恢复：把 /data/cue.txt 写成 1，或运行 sys.cue(true)。
function M.cue()
    local v = (read_file("/data/cue.txt") or "0"):gsub("%s+", "")
    if type(sys) ~= "table" or type(sys.cue) ~= "function" then return "cue=?" end
    local enable = (v == "1")     -- 没配置过就默认静音（关掉那声"滴"）
    local ok, now = pcall(sys.cue, enable, false)   -- 第二个参数 false：只是生效，不再回写文件
    if not ok then return "cue err" end
    return "cue=" .. (now and "on" or "off")
end

-- 设备能力体检：开机自动跑这一小份"只读"检查，不动任何真实引脚。
-- （之前用 pin4 做写回环，而面包板的 I2C 就在 4/5 上，直接把显示/音频总线写死，
--   触发 TG1WDT 重启循环。要真实写脚请手动跑 `caps <pin>`，自己挑空闲脚。）
function M.capcheck()
    local parts = {}
    if type(gpio) == "table" then
        -- 1) 不存在的脚必须明确报错，而不是"假装成功"
        local okbad, bad = pcall(gpio.write, 26, 1)
        parts[#parts + 1] = "pin26=" .. (((not okbad) or bad == nil or bad == false)
            and "rejected" or "ACCEPTED")
        -- 2) 22-25 在 S3 上根本不存在，切模式也要被拒
        local okm, mbad = pcall(gpio.mode, 22, "out")
        parts[#parts + 1] = "pin22=" .. (((not okm) or mbad == nil or mbad == false)
            and "rejected" or "ACCEPTED")
        -- 3) scan 里不该出现保留脚
        local oks, list = pcall(gpio.scan)
        if oks and type(list) == "table" then
            local hit = false
            for _, v in ipairs(list) do
                local n = tonumber(type(v) == "table" and v.pin or v)
                if n == 22 or n == 26 then hit = true end
            end
            parts[#parts + 1] = "scan=" .. (hit and "leaks-reserved" or "clean")
        else
            parts[#parts + 1] = "scan=?"
        end
    else
        parts[#parts + 1] = "gpio=missing"
    end
    -- net：没联网就直接标 offline（NetReady 门禁会立刻返回，不会阻塞）
    if type(net) == "table" then
        local okd, ip = pcall(net.dns, "www.baidu.com")
        if not okd or ip == nil then
            parts[#parts + 1] = "net=offline"
        else
            parts[#parts + 1] = "dns=" .. tostring(ip)
            local okh, res = pcall(net.http, "https://www.baidu.com", "HEAD", nil, nil, 4000)
            if okh and type(res) == "table" then
                parts[#parts + 1] = "https=" .. tostring(res.status)
            else
                parts[#parts + 1] = "https=fail(" .. tostring(res) .. ")"
            end
        end
    else
        parts[#parts + 1] = "net=missing"
    end
    return table.concat(parts, " ")
end

function M.boot_log(line)
    local f = io.open("/data/boot.log", "a")
    if not f then return end
    f:write(os.date("%Y-%m-%d %H:%M:%S"), " ", line, "\n")
    f:close()
end

-- 签名能力自检：拿标准测试向量验纯 Lua 的 SHA-256 / HMAC，避免"能算但算错"。
function M.crypto_check()
    local ok, sha = pcall(require, "sha256")
    if not ok then return "crypto missing" end
    local a = sha.sha256("abc")
    local b = sha.hmac_sha256("key", "The quick brown fox jumps over the lazy dog")
    local ok_a = a == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
    local ok_b = b == "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8"
    return string.format("crypto sha256=%s hmac=%s", ok_a and "ok" or ("bad:" .. a:sub(1, 8)),
        ok_b and "ok" or ("bad:" .. b:sub(1, 8)))
end

-- 首次开机做一次"标准库真调用"体检：写 /data/libcheck.txt，再写 .done 免得每次开机都跑。
-- 这不是给 agent 看的，是给串口/人看的：哪个库能真跑，一看文件就知道。
function M.libcheck()
    -- done 标记带上本脚本版本：固件升级换了一版库，就该重查一次，而不是永远 skip
    local done_path = "/data/libcheck." .. M.version .. ".done"
    if io.open(done_path, "r") then return "libcheck skipped" end
    local ok, mod = pcall(dofile, "/runtime/tools/libs.lua")
    if not ok or type(mod) ~= "table" or type(mod.run) ~= "function" then
        return "libcheck unavailable"
    end
    local ok2, text = pcall(mod.run, nil, { argv = {} })
    if not ok2 then return "libcheck error: " .. tostring(text) end
    local f = io.open("/data/libcheck.txt", "w")
    if f then
        f:write(text, "\n")
        f:close()
    end
    local done = io.open(done_path, "w")
    if done then
        done:write(os.date("%Y-%m-%d %H:%M:%S"), "\n")
        done:close()
    end
    local fails, names, details = 0, {}, {}
    for line in text:gmatch("[^\r\n]+") do
        if line:find("FAIL", 1, true) then
            fails = fails + 1
            local nm = line:match("^%s*(%S+)%s+FAIL")
            if nm then
                names[#names + 1] = nm
                -- 失败原因也带出来：串口一行能看完 usually 就是文件名 + 一句话
                local rest = line:match("FAIL%s*(.*)$") or ""
                rest = rest:gsub("^%s+", "")
                if #rest > 28 then rest = rest:sub(1, 28) .. "~" end
                if rest ~= "" then details[#details + 1] = nm .. ":" .. rest end
            end
        end
    end
    -- 只有全过才写 .done：有失败就下次开机继续报，别让问题安静下去
    if fails == 0 then
        local done = io.open(done_path, "w")
        if done then
            done:write(os.date("%Y-%m-%d %H:%M:%S"), "\n")
            done:close()
        end
    end
    if fails > 0 then
        -- 明细写进 boot.log，同时进返回值，串口就能直接看到卡在哪一步
        M.boot_log("libcheck fail: " .. table.concat(details, " | "))
        return "libcheck fail(" .. table.concat(details, " | ") .. ")"
    end
    return "libcheck all pass"
end

-- 首次开机跑一遍 busybox 命令体检（/runtime/shell/smoke.lsh），结果写 /data/shellcheck.txt。
-- 一条命令失败就停下并把行号写进来；全过才写 .done，跟 libcheck 一个套路。
function M.shellcheck()
    if io.open("/data/shellcheck.done", "r") then return "shell skipped" end
    local shell = rawget(_G, "agent_shell_api")
    if not shell or type(shell.run) ~= "function" then return "shell unavailable" end
    local buf = {}
    local rc = shell.run("sh /runtime/shell/smoke.lsh", function(s) buf[#buf + 1] = tostring(s) end)
    local text = table.concat(buf, "\n")
    local f = io.open("/data/shellcheck.txt", "w")
    if f then
        f:write(text, "\n")
        f:close()
    end
    if type(rc) == "number" and rc ~= 0 then
        local where = text:match("sh: ([^\n]+)")
        return "shell fail: " .. tostring(where or rc)
    end
    local done = io.open("/data/shellcheck.done", "w")
    if done then
        done:write(os.date("%Y-%m-%d %H:%M:%S"), "\n")
        done:close()
    end
    return "shell ok/" .. tostring(select(2, text:gsub("\n", "")) + 1) .. "l"
end

function M.run()
    local i = M.sysinfo()
    M.boot_log(string.format(
        "startup %s chip=%s rev=%s flash=%sMB psram=%sKB panel=%sx%s free=%sKB",
        M.version, tostring(i.chip), tostring(i.chip_rev), tostring(i.flash_mb),
        tostring(i.psram_kb), tostring(i.panel_w), tostring(i.panel_h), tostring(i.free_kb)))
    local disp_msg = M.display()
    local libs_msg = libs_report()
    local cue_msg = M.cue()
    M.boot_log(libs_msg)
    M.boot_log(cue_msg)
    -- 注意：M.capcheck() 故意不在开机流程里调用。
    -- 它至少要碰一次 gpio（哪怕只是让它开个失败的返回），而写/切 GPIO 会动到正在被
    -- 屏/音频使用的 I2C 脚，实测直接把开机拖成 TG1WDT 重启循环。要巡检请手动跑 `caps`。
    return string.format("startup %s | chip=%s flash=%sMB psram=%sKB | %s | %s | %s | %s | %s | %s",
        M.version, tostring(i.chip), tostring(i.flash_mb), tostring(i.psram_kb), disp_msg, libs_msg,
        M.crypto_check(), M.libcheck(), M.shellcheck(), cue_msg)
end

return M
