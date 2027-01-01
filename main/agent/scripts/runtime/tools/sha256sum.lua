-- /runtime/tools/sha256sum.lua
-- 薄封装：实现在 /runtime/lib/coreutils.lua，这里只负责把命令名接上。
local C = require("coreutils")
local M = { name = "sha256sum", usage = C.usage("sha256sum") }

function M.run(rest, ctx)
    return C.run("sha256sum", rest, ctx)
end

return M