-- /runtime/tools/find.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "find", usage = C.usage("find") }

function M.run(rest, ctx)
    return C.run("find", rest, ctx)
end

return M