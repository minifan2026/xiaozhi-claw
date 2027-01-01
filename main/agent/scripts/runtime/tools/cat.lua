-- /runtime/tools/cat.lua
local M = { name = "cat", usage = "cat [-n] <path>" }

function M.run(rest, ctx)
    local numbered = false
    local path
    for _, a in ipairs(ctx.argv) do
        if a == "-n" then numbered = true
        elseif not path then path = a end
    end
    if not path then return "usage: " .. M.usage end

    local ok, text = pcall(rt.fs.read, path)
    if not ok then return "cat: " .. tostring(text) end
    if type(text) ~= "string" then return "cat: " .. path .. ": not a file" end
    if not numbered then return text end

    local out = {}
    local i = 0
    for line in (text .. "\n"):gmatch("(.-)\n") do
        i = i + 1
        out[#out + 1] = string.format("%4d  %s", i, line)
    end
    return table.concat(out, "\n")
end

return M
