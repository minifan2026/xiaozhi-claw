-- /runtime/tools/mem.lua —— 本地环回记忆（agent 自己写、自己读）
local M = { name = "mem", usage = "mem add <text> | tail [n] | clear | path" }
local FILE = "/data/mem/notes.jsonl"

local function ensure()
    if rt.fs.mkdir then pcall(rt.fs.mkdir, "/data/mem") end
end

function M.run(rest, ctx)
    local sub = ctx.argv[1] or "tail"
    if sub == "path" then return FILE end

    if sub == "add" then
        local body = rest:match("^%S+%s*(.*)$") or ""
        if body == "" then return "usage: mem add <text>" end
        ensure()
        local stamp = os.date("%Y-%m-%dT%H:%M:%S")
        local ok, err = pcall(rt.fs.append, FILE, stamp .. "\t" .. body:gsub("[\r\n]+", " ") .. "\n")
        if not ok then return "mem: " .. tostring(err) end
        return "noted"
    end

    if sub == "clear" then
        pcall(rt.fs.write, FILE, "")
        return "memory cleared"
    end

    local n = tonumber(ctx.argv[2]) or 10
    local ok, text = pcall(rt.fs.read, FILE)
    if not ok then return "(empty memory)" end
    local all = {}
    for line in (tostring(text) .. "\n"):gmatch("(.-)\n") do
        if line ~= "" then all[#all + 1] = line end
    end
    if #all == 0 then return "(empty memory)" end
    local from = math.max(1, #all - n + 1)
    local buf = {}
    for i = from, #all do buf[#buf + 1] = all[i] end
    return table.concat(buf, "\n")
end

return M