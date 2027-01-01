-- /runtime/tools/snd.lua —— 放声音（走板子自己的 AudioCodec，不另起链路）
local M = { name = "snd", usage = "snd tone <hz> [ms] | snd vol [0..100] | snd play <file.wav> | snd info" }

function M.run(rest, ctx)
    local sub = ctx.argv[1] or "info"

    if not audio then return "audio 未编译进固件" end

    if sub == "info" then
        local ok, info = pcall(audio.info)
        if not ok then return "audio.info: " .. tostring(info) end
        return string.format("audio %dHz %dch vol=%d enabled=%s",
            info.rate, info.channels, info.volume, tostring(info.enabled))
    end

    if sub == "tone" then
        local hz = tonumber(ctx.argv[2]) or 440
        local ms = tonumber(ctx.argv[3]) or 200
        local ok, res = pcall(audio.tone, hz, ms)
        if not ok then return "snd tone: " .. tostring(res) end
        return string.format("tone %dHz %dms (%d 帧)", hz, ms, res)
    end

    if sub == "vol" then
        local v = tonumber(ctx.argv[2])
        local ok, res = pcall(audio.volume, v)
        if not ok then return "snd vol: " .. tostring(res) end
        return "volume = " .. tostring(res)
    end

    if sub == "play" then
        local path = ctx.argv[2]
        if not path then return "usage: snd play <file.wav>" end
        if not rt.fs.exists(path) then return "找不到 " .. path end
        local ok, res = pcall(audio.play, path)
        if not ok then return "snd play: " .. tostring(res) end
        return string.format("played %s (%d 帧)", path, res)
    end

    return "usage: " .. M.usage
end

return M