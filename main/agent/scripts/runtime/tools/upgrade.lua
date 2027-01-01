-- /runtime/tools/upgrade.lua —— 自定义升级（v2 里唯一能救命的流程）
--
--   upgrade status                 看暂存区/当前固件/待应用标记
--   upgrade fetch <url>            下载到 /sys/staging/app.bin（流式写入，不占 RAM）
--   upgrade apply                  写 ota_1 + 切 boot + 重启
--   upgrade apply --keep           写 ota_1 + 切 boot，但不重启
--   upgrade abort                  删暂存镜像
--   upgrade rollback               标记当前固件无效并回滚重启
--
-- 注：官方 OTA（self.upgrade_firmware）在 v2 里被 Kconfig 关掉，推官方固件会抹掉整个 app 分区。
local M = { name = "upgrade", usage = "upgrade status|fetch <url>|apply [--keep]|abort|rollback" }

local STAGING = "/sys/staging"
local IMAGE = STAGING .. "/app.bin"

local function human(n)
    if not n then return "?" end
    if n > 1024 * 1024 then return string.format("%.2f MB", n / 1048576) end
    if n > 1024 then return string.format("%.1f KB", n / 1024) end
    return tostring(n) .. " B"
end

local function image_size()
    local ok, st = pcall(rt.fs.stat, IMAGE)
    if ok and type(st) == "table" then return st.size end
    return nil
end

local function do_fetch(url, ctx)
    ctx.out("fetch " .. url .. " -> " .. IMAGE)
    if not net.download then
        return "error: net.download 未编译进固件（v2 需要流式下载绑定，不能整包进 RAM）"
    end
    local t0 = sys.millis and sys.millis() or 0
    local ok, res, err = pcall(net.download, url, IMAGE, 60000)
    if not ok then return "fetch failed: " .. tostring(res) end
    if not res then return "fetch failed: " .. tostring(err) end

    local size = type(res) == "table" and res.size or image_size()
    local dt = (sys.millis and sys.millis() or 0) - t0
    local speed = (dt > 0 and size) and string.format("%.1f KB/s", size / dt) or "?"
    ctx.out(string.format("ok: %s (%s)", human(size), speed))
    ctx.out("now run: upgrade apply")
    return 0
end

function M.run(rest, ctx)
    local sub = ctx.argv[1] or "status"
    local arg = ctx.argv[2]

    if sub == "status" then
        local pending = rt.pending and rt.pending() or false
        local size = image_size()
        ctx.out("staging : " .. (size and human(size) or "empty"))
        ctx.out("pending : " .. tostring(pending))
        ctx.out("firmware: " .. (rt.info and rt.info() or "?"))
        return 0
    end

    if sub == "fetch" then
        if not arg then return "usage: upgrade fetch <url>" end
        return do_fetch(arg, ctx)
    end

    if sub == "apply" then
        if not image_size() then return "error: 没有暂存镜像，先 upgrade fetch <url>" end
        local keep = false
        for _, a in ipairs(ctx.argv) do if a == "--keep" then keep = true end end
        ctx.out("applying " .. IMAGE .. " ...")
        local n, err = rt.ota_apply(IMAGE, not keep)
        if not n then return "apply failed: " .. tostring(err) end
        ctx.out(string.format("written %s, boot partition switched", human(n)))
        if not keep and sys.reboot then sys.reboot() end
        if not keep then ctx.out("(reboot requested)") end
        return 0
    end

    if sub == "abort" then
        if rt.fs.remove then pcall(rt.fs.remove, IMAGE) end
        ctx.out("staging cleared")
        return 0
    end

    if sub == "rollback" then
        if not rt.rollback then return "error: rt.rollback 缺失（需 esp_ota_mark_app_invalid_rollback_and_reboot 绑定）" end
        rt.rollback()
        return 0
    end

    return "usage: " .. M.usage
end

return M
