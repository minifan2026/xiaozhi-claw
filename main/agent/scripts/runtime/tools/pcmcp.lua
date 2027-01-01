-- /runtime/tools/pcmcp.lua  v1
-- 小智 -> PC（xiaozhi-pc-mcp）的入口。填一次地址+密钥，之后直接调工具。
--   pcmcp set <http://ip:7799/mcp> <key>
--   pcmcp show
--   pcmcp health
--   pcmcp tools
--   pcmcp call <tool> [json参数]
local M = { name = "pcmcp", usage = "pcmcp set <url> <key> | show | health | tools | call <tool> [json]" }

local function lib()
    local ok, mod = pcall(require, "pcmcp")
    if not ok then return nil, tostring(mod) end
    return mod
end

function M.run(rest, ctx)
    local a = ctx.argv or {}
    local sub = a[1] or "show"
    local pc, err = lib()
    if not pc then return "启动 pcmcp 库失败: " .. tostring(err) end

    if sub == "set" then
        local url, key = a[2], a[3]
        if not url then return "usage: " .. M.usage end
        if not url:match("^https?://") then url = "http://" .. url end
        if not url:match("/mcp$") then url = url .. "/mcp" end
        local ok, e = pc.save(url, key or "")
        if not ok then return "保存失败: " .. tostring(e) end
        return string.format("已保存: %s%s", url, (key and key ~= "") and "（含密钥签名）" or "（无密钥）")
    end

    if sub == "show" then
        local c = pc.config()
        return string.format("url=%s\nkey=%s", tostring(c.url), (c.key and c.key ~= "") and "已设置(签名)" or "未设置")
    end

    if sub == "health" then
        local res, e = pc.health()
        if not res then return "health 失败: " .. tostring(e) end
        return string.format("ok=%s server=%s tools=%d readonly=%s",
            tostring(res.ok), tostring(res.server), #(res.tools or {}), tostring(res.readonly))
    end

    if sub == "tools" then
        local tools, e = pc.list()
        if not tools then return "取工具列表失败: " .. tostring(e) end
        local names = {}
        for _, t in ipairs(tools) do names[#names + 1] = t.name end
        return string.format("%d 个工具: %s", #names, table.concat(names, ", "))
    end

    if sub == "call" then
        local tool = a[2]
        if not tool then return "usage: pcmcp call <tool> [json]" end
        local args = {}
        if a[3] then
            local okj, decoded = pcall(json.decode, table.concat(a, " ", 3))
            if okj and type(decoded) == "table" then args = decoded end
        end
        local res, e = pc.call(tool, args)
        if not res then return "调用失败: " .. tostring(e) end
        if type(res) == "table" and res.content then
            local parts = {}
            for _, c in ipairs(res.content) do
                if c.text then parts[#parts + 1] = c.text end
            end
            if #parts > 0 then return table.concat(parts, "\n") end
        end
        local okj, text = pcall(json.encode, res)
        return okj and text or tostring(res)
    end

    return "usage: " .. M.usage
end

return M
