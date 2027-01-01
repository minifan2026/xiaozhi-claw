-- /runtime/display/adapter.lua —— 屏幕适配（换屏只改这里，不重编译）
--
-- C 层只给事实：disp.panel() → { w, h, depth, color, rot, touch, name }
-- 这里给布局：字体、状态栏、表情位、文字区、三键样式、刷新上限。
-- 未知尺寸时用 fallback，保证换屏后至少能显示，不至于白屏。
local M = { version = "1.0.0" }

local layouts = {
    ["320x240"] = {
        font = "montserrat_14", status_h = 20, fps = 20,
        emote = { x = 110, y = 40, size = 100 },
        text = { x = 8, y = 150, w = 304, h = 80, lines = 4 },
        buttons = {
            inc = { x = 8, y = 210, w = 96, h = 28, label = "上" },
            confirm = { x = 112, y = 210, w = 96, h = 28, label = "确定" },
            dec = { x = 216, y = 210, w = 96, h = 28, label = "下" },
        },
    },
    ["240x240"] = {
        font = "montserrat_14", status_h = 18, fps = 20,
        emote = { x = 70, y = 30, size = 100 },
        text = { x = 6, y = 140, w = 228, h = 60, lines = 3 },
        buttons = {
            inc = { x = 6, y = 206, w = 72, h = 26, label = "上" },
            confirm = { x = 84, y = 206, w = 72, h = 26, label = "确定" },
            dec = { x = 162, y = 206, w = 72, h = 26, label = "下" },
        },
    },
    ["128x64"] = {
        font = "montserrat_10", status_h = 12, fps = 10,
        emote = { x = 44, y = 8, size = 40 },
        text = { x = 2, y = 26, w = 124, h = 30, lines = 2 },
        buttons = {
            inc = { x = 0, y = 52, w = 40, h = 12, label = "上" },
            confirm = { x = 44, y = 52, w = 40, h = 12, label = "确定" },
            dec = { x = 88, y = 52, w = 40, h = 12, label = "下" },
        },
    },
}

local function fallback(w, h)
    local top = math.floor(h * 0.18)
    local bh = math.max(20, math.floor(h * 0.12))
    local bw = math.floor((w - 16) / 3)
    return {
        font = (w >= 300) and "montserrat_14" or "montserrat_10",
        status_h = math.max(12, top),
        fps = (w * h > 60000) and 20 or 10,
        emote = { x = math.floor((w - math.min(w, h) * 0.4) / 2), y = top + 4,
                  size = math.floor(math.min(w, h) * 0.4) },
        text = { x = 4, y = math.floor(h * 0.62), w = w - 8,
                 h = math.floor(h * 0.26), lines = (h > 200) and 4 or 2 },
        buttons = {
            inc = { x = 8, y = h - bh - 4, w = bw, h = bh, label = "上" },
            confirm = { x = 8 + bw + 4, y = h - bh - 4, w = bw, h = bh, label = "确定" },
            dec = { x = 8 + (bw + 4) * 2, y = h - bh - 4, w = bw, h = bh, label = "下" },
        },
    }
end

-- 按面板事实挑布局
function M.for_panel(panel)
    if type(panel) ~= "table" then panel = { w = 320, h = 240 } end
    local key = tostring(panel.w) .. "x" .. tostring(panel.h)
    local l = layouts[key]
    if l then
        l.panel = panel
        l.key = key
        return l
    end
    local f = fallback(panel.w or 320, panel.h or 240)
    f.panel = panel
    f.key = key .. "(fallback)"
    return f
end

-- 当前生效布局：读面板 → 选 → 挂到 UI
function M.apply()
    if not disp or not disp.panel then return nil, "disp.panel 未编译进固件" end
    local panel = disp.panel()
    local layout = M.for_panel(panel)
    if ui and ui.mount then
        local ok, err = pcall(ui.mount, layout)
        if not ok then return nil, tostring(err) end
    end
    return layout
end

return M
