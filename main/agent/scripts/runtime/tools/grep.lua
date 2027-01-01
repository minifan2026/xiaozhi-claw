-- /runtime/tools/grep.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "grep", usage = C.usage("grep") }

function M.run(rest, ctx)
    return C.run("grep", rest, ctx)
end

return M