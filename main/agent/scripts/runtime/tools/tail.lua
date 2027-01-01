-- /runtime/tools/tail.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "tail", usage = C.usage("tail") }

function M.run(rest, ctx)
    return C.run("tail", rest, ctx)
end

return M