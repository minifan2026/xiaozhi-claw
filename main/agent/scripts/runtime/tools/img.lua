-- /runtime/tools/img.lua —— 显示 RGB565 裸图（PC 侧转好，设备只搬像素）
-- 素材格式：裸 RGB565 小端，或带 8 字节头 "XZIM" + w(2) + h(2)
local M = { name = "img", usage = "img show <file> [w h] | img off | img info" }

function M.run(rest, ctx)
    local sub = ctx.argv[1] or "info"

    if sub == "info" then
        local ok, p = pcall(disp.panel)
        if not ok then return "disp.panel: " .. tostring(p) end
        local active = (ui and ui.active and ui.active()) and "已挂布局" or "无布局"
        return string.format("panel %dx%d (%s), canvas %s", p.w, p.h, tostring(p.name), active)
    end

    if sub == "off" then
        if ui and ui.finish then pcall(ui.finish) end
        return "canvas 已释放"
    end

    if sub == "show" then
        local path = ctx.argv[2]
        if not path then return "usage: img show <file> [w h]" end
        if not rt.fs.exists(path) then return "找不到 " .. path end
        local w = tonumber(ctx.argv[3])
        local h = tonumber(ctx.argv[4])
        if not w or not h then
            local ok, p = pcall(disp.panel)
            if not ok then return "取不到面板尺寸：" .. tostring(p) end
            w, h = p.w, p.h
        end
        if not ui.begin(w, h) then return string.format("ui.begin(%d,%d) 失败：这块屏不支持 canvas 接管", w, h) end
        local ok, res = pcall(ui.blit, path, w, h)
        if not ok then return "img show: " .. tostring(res) end
        if not res then return "img show: 贴图失败（尺寸或数据不对）" end
        ui.flush()
        return string.format("shown %s (%dx%d)", path, w, h)
    end

    return "usage: " .. M.usage
end

return M