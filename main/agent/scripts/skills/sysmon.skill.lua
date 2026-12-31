-- sysmon.skill.lua —— 示例技能：读取设备状态并给出简报
--
-- 技能就是一个返回 table 的 Lua 文件，放在 /skills/<名字>.skill.lua。
-- 装载后挂在 self.skill["sysmon"]，模型可以用
--   self.agent.shell {"command": "skill run sysmon"}
-- 或
--   self.agent.skill.run {"name": "sysmon", "args": "{}"}
-- 来调用。

return {
    name = "sysmon",
    description = "读取堆内存、屏幕、运行时长，返回一句设备健康简报",
    version = "0.1.0",

    -- 可选：开机要执行的 shell 命令
    boot = {},

    run = function(args)
        local info = sys.info()
        local screen = ui.size()
        local lua_kb = math.floor((info.lua_heap or 0) / 1024)
        local heap_kb = math.floor((info.free_heap or 0) / 1024)

        local level = "正常"
        if heap_kb < 40 then
            level = "内存偏紧"
        end

        local text = string.format(
            "%s｜可用堆 %d KB，Lua 占用 %d KB，屏幕 %dx%d，已运行 %d 分钟",
            level, heap_kb, lua_kb, screen.width, screen.height,
            math.floor((info.uptime_s or 0) / 60))

        return {
            ok = true,
            level = level,
            free_heap_kb = heap_kb,
            lua_heap_kb = lua_kb,
            screen = { screen.width, screen.height },
            summary = text,
        }
    end,
}
