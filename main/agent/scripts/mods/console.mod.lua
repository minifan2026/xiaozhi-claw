-- console.mod.lua —— 示例插件：用 Lua 重画小智的界面
--
-- 插件能力（比技能高一级）：
--   * render(ctx)      接管整块屏幕，自己画（ctx 提供 fill/pixel/rect/text 与宽高）
--   * on_button(role, event)  接管 增大(inc) / 减小(dec) / 确定(confirm)
--   * autostart        默认 false；只有编译期打开 CONFIG_AGENT_MOD_ALLOW_AUTOSTART
--                      且这里是 true 时才会开机自启（有循环崩溃风险，属开发者选项）
--
-- 装载方式：self.agent.mod.load {"name": "console"}
-- 启动方式：self.agent.mod.run  {"name": "console"}

local pages = { "STATUS", "GPIO", "CLOCK" }

return {
    name = "console",
    description = "演示插件：自定义绘制 + 三个按键接管",
    autostart = false,

    -- 状态放在模块里，切页/刷新都靠它
    page = 1,
    blink = 0,

    init = function(self_mod)
        self_mod.page = 1
    end,

    render = function(ctx)
        local page = pages[console_page or 1] or pages[1]
        ctx.fill(0x001018)

        -- 顶部标题条
        ctx.rect(0, 0, ctx.width, 24, 0x0A3050)
        ctx.text(6, 4, "AGENT / " .. page, 0x8FE3FF)

        if page == "STATUS" then
            local info = sys.info()
            ctx.text(6, 40, "heap  " .. math.floor((info.free_heap or 0) / 1024) .. " KB", 0xE0E0E0)
            ctx.text(6, 60, "lua   " .. math.floor((info.lua_heap or 0) / 1024) .. " KB", 0xE0E0E0)
            ctx.text(6, 80, "up    " .. math.floor((info.uptime_s or 0) / 60) .. " min", 0xE0E0E0)
        elseif page == "GPIO" then
            local scan = gpio.scan()
            local y = 36
            local shown = 0
            for pin = 0, 20 do
                local value = scan.levels[tostring(pin)]
                if value ~= nil then
                    ctx.rect(6, y, 10, 10, value == 1 and 0x33FF88 or 0x223344)
                    ctx.text(24, y - 2, "GPIO" .. pin .. " = " .. value, 0xC0C0C0)
                    y = y + 16
                    shown = shown + 1
                    if shown >= 8 then
                        break
                    end
                end
            end
        else
            local t = os.date("*t")
            ctx.text(6, 44, string.format("%02d:%02d:%02d", t.hour, t.min, t.sec), 0xFFFFFF)
            ctx.text(6, 74, os.date("%Y-%m-%d"), 0x9AA0A6)
        end

        -- 底部提示
        ctx.text(6, ctx.height - 20, "inc/dec 翻页   confirm 返回原生界面", 0x6A7A8A)
    end,

    on_button = function(role, event)
        if event ~= "click" then
            return true  -- 长按/双击这里不处理，但也别让它落到原生逻辑
        end
        if role == "inc" then
            console_page = math.min(#pages, (console_page or 1) + 1)
            return true
        elseif role == "dec" then
            console_page = math.max(1, (console_page or 1) - 1)
            return true
        elseif role == "confirm" then
            -- 交还给原生界面
            AGENT_CORE.stop_mod("console")
            return true
        end
        return false
    end,
}
