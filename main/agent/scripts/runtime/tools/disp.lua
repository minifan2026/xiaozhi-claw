-- /runtime/tools/disp.lua —— 看/切屏幕适配模块
local M = { name = "disp", usage = "disp [panel|apply|layouts]" }
local ADAPTER = "/runtime/display/adapter.lua"

local function load_adapter()
    local ok, mod = pcall(sys.exec, ADAPTER)
    if not ok then return nil, tostring(mod) end
    if type(mod) ~= "table" then return nil, "adapter.lua 必须 return table" end
    return mod
end

function M.run(rest, ctx)
    local sub = ctx.argv[1] or "show"

    if sub == "panel" then
        if not disp or not disp.panel then return "disp.panel 未编译进固件" end
        local p = disp.panel()
        local keys = {}
        for k in pairs(p) do keys[#keys + 1] = k end
        table.sort(keys)
        local out = {}
        for _, k in ipairs(keys) do out[#out + 1] = string.format("  %-8s %s", k, tostring(p[k])) end
        return "panel:\n" .. table.concat(out, "\n")
    end

    local adapter, err = load_adapter()
    if not adapter then return "disp: " .. tostring(err) end

    if sub == "apply" then
        local ok, layout = pcall(adapter.apply)
        if not ok then return "apply failed: " .. tostring(layout) end
        if not layout then return "apply failed: 没有 disp.panel / ui.mount 绑定" end
        ctx.out("applied layout " .. tostring(layout.key) .. " (fps " .. tostring(layout.fps) .. ")")
        return 0
    end

    if sub == "off" then
        if ui and ui.unmount then
            pcall(ui.unmount)
            return "layout unmounted，回到原生界面"
        end
        return "ui.unmount 未编译进固件"
    end

    if sub == "layouts" then
        -- adapter 内部表不导出，这里按已知事实试探常见分辨率
        local out = {}
        for _, wh in ipairs({ {320, 240}, {240, 240}, {128, 64}, {480, 320} }) do
            local l = adapter.for_panel({ w = wh[1], h = wh[2] })
            out[#out + 1] = string.format("%4dx%-4d -> %s  font=%s fps=%s", wh[1], wh[2],
                tostring(l.key), tostring(l.font), tostring(l.fps))
        end
        return table.concat(out, "\n")
    end

    -- show
    local p = (disp and disp.panel) and disp.panel() or { w = 320, h = 240, name = "unknown" }
    local l = adapter.for_panel(p)
    return string.format("panel %dx%d (%s) -> layout %s, adapter v%s",
        p.w, p.h, tostring(p.name), tostring(l.key), tostring(adapter.version))
end

return M
