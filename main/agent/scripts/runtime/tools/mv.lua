-- /runtime/tools/mv.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "mv", usage = C.usage("mv") }

function M.run(rest, ctx)
    return C.run("mv", rest, ctx)
end

return M