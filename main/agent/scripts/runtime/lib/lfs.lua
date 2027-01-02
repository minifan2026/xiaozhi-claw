-- /runtime/lib/lfs.lua —— LuaFileSystem 兼容层（纯 Lua，走 rt.fs）
--
-- 不是原版 lfs 的 C 扩展，是把同一套 API 落在设备的 VFS 上：
--   lfs.attributes(path) -> {mode="file"|"directory", size=, modification=, ...} | nil, err
--   lfs.dir(path)        -> 迭代器，产出 "."、".." 和目录项名字
--   lfs.mkdir(path)      -> true | nil, err
--   lfs.rmdir(path)      -> true | nil, err
--   lfs.remove(path)     -> 删文件（原版 lfs 没有，这里补上）
--   lfs.touch(path)      -> 建空文件/更新时间戳
--   lfs.currentdir()     -> "/"（设备只有一个根）
--   lfs.chdir/setmode    -> 空操作，返回 true（设备上没意义，但让老代码不炸）
local M = { _VERSION = "LuaFileSystem 1.8.0 (device shim)", _NAME = "lfs" }

local function fs()
    return (rt and rt.fs) or {}
end

local function exists(path)
    if type(fs().exists) == "function" then
        local ok, v = pcall(fs().exists, path)
        return ok and v or false
    end
    local ok, st = pcall(fs().stat, path)
    return ok and st ~= nil
end

function M.attributes(path, field)
    if type(path) ~= "string" then return nil, "path must be a string" end
    local ok, st = pcall(function() return fs().stat(path) end)
    if not ok or st == nil then
        -- SPIFFS 是扁平文件系统：目录是虚拟的，stat("/data") 这类挂载根会失败，
        -- 但能 list 出来就一定是个目录。所以 stat 失败时用 list 兜一层。
        local is_dir = false
        if type(fs().list) == "function" then
            local lok, items = pcall(fs().list, path)
            is_dir = lok and items ~= nil
        end
        if not is_dir then
            return nil, string.format("%s: No such file or directory", path)
        end
        st = { type = "dir", size = 0, mtime = 0 }
    end
    local t = {
        mode = (st.type == "dir") and "directory" or "file",
        size = tonumber(st.size) or 0,
        modification = tonumber(st.mtime) or 0,
        access = tonumber(st.mtime) or 0,
        change = tonumber(st.mtime) or 0,
        dev = 0,
        ino = 0,
        nlink = 1,
        uid = 0,
        gid = 0,
        permissions = (st.type == "dir") and "rwxr-xr-x" or "rw-r--r--",
        blocks = 0,
        blksize = 512,
    }
    if field then return t[field] end
    return t
end

function M.dir(path)
    if type(path) ~= "string" then path = "/" end
    local list, err = nil, nil
    if type(fs().list) == "function" then
        local ok, v = pcall(fs().list, path)
        if ok then list = v else err = tostring(v) end
    end
    local names, i = { ".", ".." }, 0
    if list then
        for _, e in ipairs(list) do
            names[#names + 1] = e.name or tostring(e)
        end
    end
    return function()
        i = i + 1
        local n = names[i]
        if n == nil and err then
            local e = err
            err = nil
            return nil, e
        end
        return n
    end
end

function M.mkdir(path)
    local ok, r = pcall(fs().mkdir, path)
    if ok and r then return true end
    -- 已经存在也算成功，跟 lfs 一致
    if exists(path) then return true end
    return nil, string.format("%s: cannot create directory", tostring(path))
end

function M.rmdir(path)
    local st = M.attributes(path)
    if st and st.mode ~= "directory" then
        return nil, string.format("%s: Not a directory", tostring(path))
    end
    local ok, r = pcall(fs().remove, path)
    if ok and r then return true end
    return nil, string.format("%s: cannot remove directory", tostring(path))
end

function M.remove(path)
    local ok, r = pcall(fs().remove, path)
    if ok and r then return true end
    return nil, string.format("%s: cannot remove", tostring(path))
end

function M.touch(path)
    local ok = type(fs().write) == "function" and select(1, pcall(fs().write, path, ""))
    if ok then return true end
    return nil, string.format("%s: cannot touch", tostring(path))
end

function M.currentdir() return "/" end
function M.chdir(_) return true end
function M.setmode(_) return true end
function M.symlinkattributes(path, field) return M.attributes(path, field) end
function M.link(_) return nil, "link: not supported on device" end

return M
