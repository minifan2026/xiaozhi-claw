-- /runtime/tools/install.lua —— 把设备上的文件装进运行时（只能 user 级）
-- 系统级目标（/sys 提示词、/runtime/lib、/runtime/display 屏幕适配、shell.lua 本体）
-- 会被 C 层直接拒绝：那些能改 UI / 换内核的操作必须人手动做。
local M = {
    name = "install",
    usage = "install <src> <dst>   把 src 装到 /data 或 /runtime/{tools,skills,mods,shell,user,cache}",
}

function M.run(rest, ctx)
    local src, dst = ctx.argv[1], ctx.argv[2]
    if not dst then return "usage: " .. M.usage end
    local ok, res = pcall(sys.install_file, src, dst)
    if not ok then return "install: " .. tostring(res) end
    return string.format("installed %s (%d bytes)", dst, res)
end

return M