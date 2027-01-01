-- /runtime/tools/ls.lua
local M = { name = "ls", usage = "ls [path]   默认 /runtime" }

function M.run(rest, ctx)
    local path = ctx.argv[1] or "/runtime"
    local ok, list = pcall(rt.fs.list, path)
    if not ok then return "ls: " .. tostring(list) end
    if type(list) ~= "table" then return "ls: " .. path .. ": " .. tostring(list) end

    local out = {}
    for _, it in ipairs(list) do
        if type(it) == "string" then
            out[#out + 1] = it
        else
            local kind = it.type or (it.dir and "dir" or "file")
            out[#out + 1] = string.format("%-5s %8s  %s", tostring(kind),
                it.size and tostring(it.size) or "-", tostring(it.name or "?"))
        end
    end
    if #out == 0 then return "(empty) " .. path end
    return table.concat(out, "\n")
end

return M
