-- /runtime/tools/disp.lua —— 看屏幕事实（不再有布局/覆盖层）
--
-- 屏幕长什么样由小智原生 UI 决定；这个工具只负责把固件看到的屏幕事实摊出来，
-- 方便换屏、排障、或者给 Lua 屏驱模块（/runtime/display/panel_<w>x<h>.lua）取参数。
local M = { name = "disp", usage = "disp [panel|size]" }

local function panel()
    if not disp or not disp.panel then return nil, "disp.panel 未编译进固件" end
    local ok, p = pcall(disp.panel)
    if not ok then return nil, tostring(p) end
    if type(p) ~= "table" then return nil, "disp.panel 返回了非表" end
    return p
end

function M.run(rest, ctx)
    local sub = ctx.argv[1] or "show"
    local p, err = panel()
    if not p then return "disp: " .. tostring(err) end

    if sub == "size" then
        return string.format("%dx%d", p.w or 0, p.h or 0)
    end

    if sub == "panel" then
        local keys = {}
        for k in pairs(p) do keys[#keys + 1] = k end
        table.sort(keys)
        local out = {}
        for _, k in ipairs(keys) do out[#out + 1] = string.format("  %-8s %s", k, tostring(p[k])) end
        return "panel:\n" .. table.concat(out, "\n")
    end

    return string.format("panel %dx%d (%s) depth=%s color=%s touch=%s",
        p.w or 0, p.h or 0, tostring(p.name), tostring(p.depth), tostring(p.color), tostring(p.touch))
end

return M
