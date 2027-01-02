-- /runtime/lib/coreutils.lua —— 单用户 busybox 的"命令实现体"
--
-- 为什么集中在一个文件：设备 SPIFFS 文件数多一个就多一点开销，而每个命令的实现
-- 都只有几十行。这里放实现，/runtime/tools/<name>.lua 只做 4 行转发，
-- 于是"删掉一个文件 = 删掉一条命令"依然成立，改实现也只需要动这一处。
--
-- 约定：所有命令都按 shell 的工具契约来
--   C.run("cp", rest, ctx)   ctx.argv 已切好   ctx.out 输出
-- 返回 string / number(退出码)，和别的工具一致。
local M = {}

-- ---------------------------------------------------------------- 基础工具

local FS = nil
local function fs()
    if FS then return FS end
    FS = (rt and rt.fs) or nil
    return FS
end

function M.split(s)
    local t = {}
    for w in tostring(s or ""):gmatch("%S+") do t[#t + 1] = w end
    return t
end

local function read(path)
    local f = fs()
    if not f then return nil, "no rt.fs" end
    local ok, data = pcall(f.read, path)
    if not ok then return nil, tostring(data) end
    return data
end

local function write(path, data)
    local f = fs()
    if not f then return nil, "no rt.fs" end
    local ok, res = pcall(f.write, path, data)
    if not ok then return nil, tostring(res) end
    return true
end

local function append(path, data)
    local f = fs()
    if not f then return nil, "no rt.fs" end
    local ok, res = pcall(f.append, path, data)
    if not ok then return nil, tostring(res) end
    return true
end

local function stat(path)
    local f = fs()
    if not f or not f.stat then return nil end
    local ok, st = pcall(f.stat, path)
    if not ok or type(st) ~= "table" then return nil end
    return st
end

local function is_dir(path)
    local st = stat(path)
    return st ~= nil and st.type == "dir"
end

local function exists(path)
    return stat(path) ~= nil
end

local function list(path)
    local f = fs()
    if not f then return {} end
    local ok, items = pcall(f.list, path)
    if not ok or type(items) ~= "table" then return {} end
    return items
end

local function basename(path)
    return (tostring(path):gsub("/+$", ""):match("([^/]+)$")) or path
end

local function dirname(path)
    local d = tostring(path):match("^(.*)/[^/]*$")
    if not d or d == "" then return "/" end
    return d
end

local function join(a, b)
    if a:sub(-1) == "/" then return a .. b end
    return a .. "/" .. b
end

function M.human(n)
    n = tonumber(n) or 0
    if n < 1024 then return string.format("%dB", n) end
    if n < 1024 * 1024 then return string.format("%.1fK", n / 1024) end
    return string.format("%.1fM", n / 1024 / 1024)
end

local function text_lines(text)
    local t = {}
    for line in (tostring(text) .. "\n"):gmatch("(.-)\n") do
        t[#t + 1] = line:gsub("\r$", "")
    end
    -- 末尾因为补了一个 \n，会多出一个空串；文本本身以 \n 结尾时要去掉
    if #t > 0 and t[#t] == "" then t[#t] = nil end
    return t
end

-- 逐层遍历；cb(path, item) 返回 false 可停止向下
local function walk(path, cb, depth, max_depth)
    depth = depth or 0
    if max_depth and depth > max_depth then return end
    for _, it in ipairs(list(path)) do
        local name = (type(it) == "table") and it.name or tostring(it)
        local kind = (type(it) == "table") and (it.type or "file") or "file"
        local full = join(path, name)
        local size = (type(it) == "table") and (it.size or 0) or 0
        if cb(full, name, kind, size) ~= false and kind == "dir" then
            walk(full, cb, depth + 1, max_depth)
        end
    end
end
M.walk = walk

-- 简易通配：* ? 转 Lua pattern
local function glob_to_pattern(p)
    local s = p:gsub("[%.%-%+%[%]%(%)%$%^%%]", "%%%0")
    s = s:gsub("%*", ".*"):gsub("%?", ".")
    return "^" .. s .. "$"
end

-- 参数解析：返回 opts 表 + 位置参数表。spec 里写允许的短选项，如 "-nrc"
local function parse(argv, spec)
    local opts, args = {}, {}
    local i = 1
    while i <= #argv do
        local a = argv[i]
        if a == "--" then
            i = i + 1
            while i <= #argv do args[#args + 1] = argv[i]; i = i + 1 end
            break
        elseif a:sub(1, 2) == "--" then
            opts[a:sub(3)] = true
        elseif a:sub(1, 1) == "-" and #a > 1 then
            local unknown
            for c in a:sub(2):gmatch(".") do
                if spec and spec:find(c, 1, true) then
                    opts[c] = true
                else
                    unknown = c
                end
            end
            if unknown then opts.bad = "-" .. unknown end
        else
            args[#args + 1] = a
        end
        i = i + 1
    end
    return opts, args
end

-- 带值选项：返回 opts 值表 + 位置参数（支持 -n 5 与 -n5）
local function parse_val(argv, valspec, spec)
    local opts, args = {}, {}
    local i = 1
    while i <= #argv do
        local a = argv[i]
        if a == "--" then
            i = i + 1
            while i <= #argv do args[#args + 1] = argv[i]; i = i + 1 end
            break
        elseif a:sub(1, 2) == "--" then
            opts[a:sub(3)] = true
        elseif a:sub(1, 1) == "-" and #a > 1 then
            local c = a:sub(2, 2)
            if valspec:find(c, 1, true) then
                local v = a:sub(3)
                if v == "" then
                    i = i + 1
                    v = argv[i]
                end
                opts[c] = v
            else
                for ch in a:sub(2):gmatch(".") do opts[ch] = true end
            end
        else
            args[#args + 1] = a
        end
        i = i + 1
    end
    return opts, args
end

local function each_input(args, fn)
    -- 没有文件参数时读 /dev/null 式的空输入：设备没有 stdin，直接报用法
    if #args == 0 then return nil, "缺少文件参数（设备没有 stdin，请显式给路径）" end
    local ok_all = true
    for _, path in ipairs(args) do
        local data, err = read(path)
        if not data then
            ok_all = false
            fn(nil, path, err)
        else
            fn(data, path)
        end
    end
    return ok_all
end

-- ---------------------------------------------------------------- 命令实现

local C = {}

-- 用法表：wrapper 拿它填 usage，help 也用得到
local USAGE = {
    echo = "echo [-n] <text...> [> path | >> path]",
    cp = "cp [-r] <src> <dst>",
    mv = "mv <src> <dst>",
    rm = "rm [-r] <path...>",
    mkdir = "mkdir [-p] <path...>",
    touch = "touch <path...>",
    stat = "stat <path>",
    head = "head [-n N] <path>",
    tail = "tail [-n N | -c N] <path>",
    wc = "wc [-l] [-w] [-c] <path...>",
    grep = "grep [-i] [-n] [-v] [-c] [-E] <pattern> <path...>",
    sort = "sort [-r] [-n] [-u] <path>",
    uniq = "uniq [-c] <path>",
    cut = "cut [-d delim] [-f 1,3] <path>",
    df = "df",
    du = "du [-s] [path]",
    date = "date [+format]",
    uptime = "uptime",
    sleep = "sleep <seconds>",
    hexdump = "hexdump [-C] <path> [offset] [len]",
    base64 = "base64 [-d] <path | -s text> [-o out]",
    sha256sum = "sha256sum <path...> | sha256sum -s <text>",
    wget = "wget <url> [-o path]",
    curl = "curl [-X method] [-d body] [-o path] <url>",
    which = "which <cmd>",
    tree = "tree [path] [depth]",
    find = "find [path] [pattern]",
    uname = "uname",
    newtool = "newtool <name> [usage...]    生成一个工具骨架到 /runtime/tools/",
    sh = "sh <file.lsh> | sh -e \"cmd; cmd\"",
}

function M.usage(name)
    return USAGE[name] or (name .. " [?]")
end

function C.echo(rest, ctx)
    local opts, args = parse(ctx.argv, "nE")
    local text, target, mode = {}, nil, "w"
    local i = 1
    while i <= #args do
        local a = args[i]
        if a == ">" or a == ">>" then
            target = args[i + 1]
            mode = (a == ">>") and "a" or "w"
            i = i + 2
        else
            text[#text + 1] = a
            i = i + 1
        end
    end
    local body = table.concat(text, " ")
    if not opts.n then body = body .. "\n" end
    if target then
        if not target:match("^/") then target = "/data/" .. target end
        local ok, err = (mode == "a") and append(target, body) or write(target, body)
        if not ok then return "echo: " .. tostring(err) end
        return ""
    end
    return body:gsub("\n$", "")
end

local function copy_into(src, dst)
    local data, err = read(src)
    if not data then return nil, err end
    local ok, werr = write(dst, data)
    if not ok then return nil, werr end
    return true
end

function C.cp(rest, ctx)
    local opts, args = parse(ctx.argv, "rv")
    if #args < 2 then return "usage: " .. M.usage("cp") end
    local dst = args[#args]
    local n = 0
    for i = 1, #args - 1 do
        local src = args[i]
        local target = dst
        if is_dir(dst) then target = join(dst, basename(src)) end
        if is_dir(src) then
            if not opts.r then return "cp: " .. src .. " is a directory (use -r)" end
            local queue = { { src, target } }
            while #queue > 0 do
                local pair = table.remove(queue, 1)
                local ok, err = (fs().mkdir)(pair[2])
                if not ok then return "cp: " .. tostring(err) end
                for _, it in ipairs(list(pair[1])) do
                    local name = (type(it) == "table") and it.name or tostring(it)
                    local kind = (type(it) == "table") and (it.type or "file") or "file"
                    local s2, d2 = join(pair[1], name), join(pair[2], name)
                    if kind == "dir" then
                        queue[#queue + 1] = { s2, d2 }
                    else
                        local ok2, err2 = copy_into(s2, d2)
                        if not ok2 then return "cp: " .. tostring(err2) end
                        n = n + 1
                    end
                end
            end
        else
            local ok, err = copy_into(src, target)
            if not ok then return "cp: " .. tostring(err) end
            n = n + 1
        end
    end
    if opts.v then return string.format("copied %d file(s) -> %s", n, dst) end
    return ""
end

function C.mv(rest, ctx)
    local opts, args = parse(ctx.argv, "v")
    if #args ~= 2 then return "usage: " .. M.usage("mv") end
    local src, dst = args[1], args[2]
    if is_dir(dst) then dst = join(dst, basename(src)) end
    local ok, err = copy_into(src, dst)
    if not ok then
        -- 目录用 copy+删 的方式搬
        if is_dir(src) then
            local rc = C.cp(src .. " " .. dst .. " -r", { argv = { "-r", src, dst }, out = ctx.out })
            if type(rc) == "string" and rc ~= "" then return rc end
        else
            return "mv: " .. tostring(err)
        end
    end
    local rok = pcall(fs().remove, src)
    if not rok then
        -- 目录需要递归删
        local rc = C.rm(src .. " -r", { argv = { "-r", src }, out = ctx.out })
        if type(rc) == "string" and rc ~= "" then return rc end
    end
    if opts.v then return string.format("moved %s -> %s", src, dst) end
    return ""
end

function C.rm(rest, ctx)
    local opts, args = parse(ctx.argv, "rfv")
    if #args == 0 then return "usage: " .. M.usage("rm") end
    local n = 0
    local function rm_one(path)
        if is_dir(path) then
            if not opts.r then return "rm: " .. path .. " is a directory (use -r)" end
            for _, it in ipairs(list(path)) do
                local name = (type(it) == "table") and it.name or tostring(it)
                local err = rm_one(join(path, name))
                if err then return err end
            end
            local ok, err = pcall(fs().remove, path)
            if not ok then return "rm: " .. tostring(err) end
        else
            local ok, err = pcall(fs().remove, path)
            if not ok then return "rm: " .. tostring(err) end
        end
        n = n + 1
        return nil
    end
    for _, path in ipairs(args) do
        local err = rm_one(path)
        if err then return err end
    end
    if opts.v then return string.format("removed %d", n) end
    return ""
end

function C.mkdir(rest, ctx)
    local opts, args = parse(ctx.argv, "pv")
    if #args == 0 then return "usage: " .. M.usage("mkdir") end
    for _, path in ipairs(args) do
        local parts, cur = {}, ""
        for seg in path:gmatch("[^/]+") do
            parts[#parts + 1] = seg
        end
        for i, seg in ipairs(parts) do
            cur = cur .. "/" .. seg
            if not is_dir(cur) then
                local ok, err = pcall(fs().mkdir, cur)
                if not ok then return "mkdir: " .. tostring(err) end
            end
            if not opts.p and i < #parts then
                -- 没有 -p 时也允许逐级建（设备上几乎不会踩权限问题），保持好用优先
            end
        end
    end
    if opts.v then return "created " .. table.concat(args, " ") end
    return ""
end

function C.touch(rest, ctx)
    local _, args = parse(ctx.argv, "")
    if #args == 0 then return "usage: " .. M.usage("touch") end
    for _, path in ipairs(args) do
        if not exists(path) then
            local ok, err = write(path, "")
            if not ok then return "touch: " .. tostring(err) end
        end
    end
    return ""
end

function C.stat(rest, ctx)
    local _, args = parse(ctx.argv, "")
    local path = args[1]
    if not path then return "usage: " .. M.usage("stat") end
    local st = stat(path)
    if not st then return "stat: " .. path .. ": no such file" end
    local when = ""
    if st.mtime and st.mtime > 0 then
        local ok, d = pcall(os.date, "%Y-%m-%d %H:%M:%S", st.mtime)
        when = ok and d or ""
    end
    return string.format("%s\n  type=%s size=%s (%s) mtime=%s", path, tostring(st.type),
        tostring(st.size or 0), M.human(st.size or 0), when ~= "" and when or "-")
end

function C.head(rest, ctx)
    local opts, args = parse_val(ctx.argv, "n", "")
    local path = args[1]
    if not path then return "usage: " .. M.usage("head") end
    local data, err = read(path)
    if not data then return "head: " .. tostring(err) end
    local n = tonumber(opts.n) or 10
    local out, i = {}, 0
    for line in (data .. "\n"):gmatch("(.-)\n") do
        i = i + 1
        if i > n then break end
        out[#out + 1] = line
    end
    return table.concat(out, "\n")
end

function C.tail(rest, ctx)
    local opts, args = parse_val(ctx.argv, "nc", "")
    local path = args[1]
    if not path then return "usage: " .. M.usage("tail") end
    local data, err = read(path)
    if not data then return "tail: " .. tostring(err) end
    if opts.c then
        local n = tonumber(opts.c) or 512
        if n >= #data then return data end
        return data:sub(#data - n + 1)
    end
    local n = tonumber(opts.n) or 10
    local all = text_lines(data)
    local from = math.max(1, #all - n + 1)
    local out = {}
    for i = from, #all do out[#out + 1] = all[i] end
    return table.concat(out, "\n")
end

function C.wc(rest, ctx)
    local opts, args = parse(ctx.argv, "lwc")
    local want_all = not (opts.l or opts.w or opts.c)
    local rows = {}
    local tl, tw, tc = 0, 0, 0
    each_input(args, function(data, path, err)
        if not data then
            rows[#rows + 1] = "wc: " .. path .. ": " .. tostring(err)
            return
        end
        local l = 0
        for _ in data:gmatch("\n") do l = l + 1 end
        if data:sub(-1) ~= "\n" and #data > 0 then l = l + 1 end
        local w = 0
        for _ in data:gmatch("%S+") do w = w + 1 end
        local c = #data
        tl, tw, tc = tl + l, tw + w, tc + c
        local parts = {}
        if want_all or opts.l then parts[#parts + 1] = tostring(l) end
        if want_all or opts.w then parts[#parts + 1] = tostring(w) end
        if want_all or opts.c then parts[#parts + 1] = tostring(c) end
        rows[#rows + 1] = table.concat(parts, " ") .. "  " .. path
    end)
    if #args > 1 then
        local parts = {}
        if want_all or opts.l then parts[#parts + 1] = tostring(tl) end
        if want_all or opts.w then parts[#parts + 1] = tostring(tw) end
        if want_all or opts.c then parts[#parts + 1] = tostring(tc) end
        rows[#rows + 1] = table.concat(parts, " ") .. "  total"
    end
    if #rows == 0 then return "usage: " .. M.usage("wc") end
    return table.concat(rows, "\n")
end

function C.grep(rest, ctx)
    local opts, args = parse(ctx.argv, "invEc")
    local pattern = args[1]
    if not pattern then return "usage: " .. M.usage("grep") end
    local files = {}
    for i = 2, #args do files[#files + 1] = args[i] end
    local needle = opts.i and pattern:lower() or pattern
    local shown, matched = 0, 0
    local rows = {}
    each_input(files, function(data, path, err)
        if not data then
            rows[#rows + 1] = "grep: " .. path .. ": " .. tostring(err)
            return
        end
        local n = 0
        for line in (data .. "\n"):gmatch("(.-)\n") do
            n = n + 1
            local hay = opts.i and line:lower() or line
            local hit
            if opts.E then
                hit = hay:find(needle) ~= nil
            else
                hit = hay:find(needle, 1, true) ~= nil
            end
            if opts.v then hit = not hit end
            if hit then
                matched = matched + 1
                if not opts.c then
                    local prefix = ""
                    if opts.n then prefix = prefix .. n .. ":" end
                    if #files > 1 then prefix = path .. ":" .. prefix end
                    rows[#rows + 1] = prefix .. line
                    shown = shown + 1
                end
            end
        end
    end)
    if opts.c then
        rows[#rows + 1] = tostring(matched)
    end
    if #rows == 0 then return "" end
    return table.concat(rows, "\n")
end

function C.sort(rest, ctx)
    local opts, args = parse(ctx.argv, "rnu")
    local path = args[1]
    if not path then return "usage: " .. M.usage("sort") end
    local data, err = read(path)
    if not data then return "sort: " .. tostring(err) end
    local lines = text_lines(data)
    if opts.n then
        for i, v in ipairs(lines) do
            local num = tonumber(v:match("^%s*([%-%d%.]+)"))
            lines[i] = { text = v, key = num or 0 }
        end
        table.sort(lines, function(a, b)
            if opts.r then return a.key > b.key end
            return a.key < b.key
        end)
        for i, v in ipairs(lines) do lines[i] = v.text end
    else
        table.sort(lines, function(a, b)
            if opts.r then return a > b end
            return a < b
        end)
    end
    if opts.u then
        local out = {}
        local last
        for _, v in ipairs(lines) do
            if v ~= last then out[#out + 1] = v end
            last = v
        end
        lines = out
    end
    return table.concat(lines, "\n")
end

function C.uniq(rest, ctx)
    local opts, args = parse(ctx.argv, "c")
    local path = args[1]
    if not path then return "usage: " .. M.usage("uniq") end
    local data, err = read(path)
    if not data then return "uniq: " .. tostring(err) end
    local out, last, count = {}, nil, 0
    local function flush()
        if last ~= nil then
            if opts.c then
                out[#out + 1] = string.format("%7d %s", count, last)
            else
                out[#out + 1] = last
            end
        end
    end
    for _, line in ipairs(text_lines(data)) do
        if line == last then
            count = count + 1
        else
            flush()
            last, count = line, 1
        end
    end
    flush()
    return table.concat(out, "\n")
end

function C.cut(rest, ctx)
    local opts, args = parse_val(ctx.argv, "df", "")
    local path = args[1]
    if not path then return "usage: " .. M.usage("cut") end
    local delim = opts.d or "\t"
    if #delim ~= 1 then return "cut: 只支持单字符分隔符" end
    local fields = {}
    for n in tostring(opts.f or "1"):gmatch("%d+") do fields[#fields + 1] = tonumber(n) end
    local data, err = read(path)
    if not data then return "cut: " .. tostring(err) end
    local out = {}
    for _, line in ipairs(text_lines(data)) do
        local cols = {}
        local start = 1
        while true do
            local p = line:find(delim, start, true)
            if not p then
                cols[#cols + 1] = line:sub(start)
                break
            end
            cols[#cols + 1] = line:sub(start, p - 1)
            start = p + 1
        end
        local picked = {}
        for _, idx in ipairs(fields) do picked[#picked + 1] = cols[idx] or "" end
        out[#out + 1] = table.concat(picked, delim)
    end
    return table.concat(out, "\n")
end

function C.df(rest, ctx)
    local ok, space = pcall(rt.space)
    if not ok or type(space) ~= "table" then return "df: rt.space 不可用" end
    local rows = { string.format("%-10s %10s %10s %10s", "mount", "total", "used", "free") }
    for _, name in ipairs({ "runtime", "sys", "data" }) do
        local s = space[name]
        if type(s) == "table" then
            rows[#rows + 1] = string.format("%-10s %10s %10s %10s", "/" .. name,
                M.human(s.total), M.human(s.used), M.human(s.free_bytes or s.free))
        end
    end
    return table.concat(rows, "\n")
end

function C.du(rest, ctx)
    local opts, args = parse(ctx.argv, "s")
    local root = args[1] or "/runtime"
    local total = 0
    local rows = {}
    if is_dir(root) then
        walk(root, function(full, name, kind, size)
            total = total + (size or 0)
            if not opts.s then rows[#rows + 1] = string.format("%8s  %s", M.human(size or 0), full) end
        end)
    else
        local st = stat(root)
        if not st then return "du: " .. root .. ": no such file" end
        total = st.size or 0
        if not opts.s then rows[#rows + 1] = string.format("%8s  %s", M.human(total), root) end
    end
    rows[#rows + 1] = string.format("%8s  %s (total)", M.human(total), root)
    return table.concat(rows, "\n")
end

function C.date(rest, ctx)
    local fmt = ctx.argv[1]
    if fmt and fmt:sub(1, 1) == "+" then fmt = fmt:sub(2) end
    fmt = fmt or "%Y-%m-%d %H:%M:%S %a"
    local ok, text = pcall(os.date, fmt)
    if not ok then return "date: " .. tostring(text) end
    if fmt == "%s" then return tostring(os.time()) end
    return text
end

function C.uptime(rest, ctx)
    local ok, info = pcall(sys.info)
    if not ok or type(info) ~= "table" then return "uptime: sys.info 不可用" end
    local up = tonumber(info.uptime_s) or 0
    return string.format("up %dh%02dm%02ds  heap %s free / %s min  psram %s free", math.floor(up / 3600),
        math.floor((up % 3600) / 60), up % 60, M.human(info.free_heap or 0), M.human(info.min_free_heap or 0),
        M.human(info.free_psram or 0))
end

function C.sleep(rest, ctx)
    local n = tonumber(ctx.argv[1])
    if not n then return "usage: " .. M.usage("sleep") end
    if n > 30 then n = 30 end
    if sys.delay then sys.delay(math.floor(n * 1000)) end
    return ""
end

local function hex2(b)
    return string.format("%02x", b)
end

function C.hexdump(rest, ctx)
    local opts, args = parse(ctx.argv, "C")
    local path = args[1]
    if not path then return "usage: " .. M.usage("hexdump") end
    local data, err = read(path)
    if not data then return "hexdump: " .. tostring(err) end
    local off = tonumber(args[2]) or 1
    local len = tonumber(args[3]) or 256
    if len > 1024 then len = 1024 end
    local out = {}
    local pos = off
    while pos <= #data and (#out * 16) < len do
        local chunk = data:sub(pos, math.min(pos + 15, #data))
        local hex, asc = {}, {}
        for i = 1, #chunk do
            local b = chunk:byte(i)
            hex[#hex + 1] = hex2(b)
            asc[#asc + 1] = (b >= 32 and b < 127) and string.char(b) or "."
        end
        out[#out + 1] = string.format("%08x  %-48s |%s|", pos - 1, table.concat(hex, " "),
            table.concat(asc))
        pos = pos + 16
    end
    return table.concat(out, "\n")
end

local B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"

local function b64encode(s)
    local out = {}
    local i = 1
    while i <= #s do
        local a, b, c = s:byte(i), s:byte(i + 1), s:byte(i + 2)
        local n = (a or 0) * 65536 + (b or 0) * 256 + (c or 0)
        local c1 = math.floor(n / 262144) % 64
        local c2 = math.floor(n / 4096) % 64
        local c3 = math.floor(n / 64) % 64
        local c4 = n % 64
        local quad = B64:sub(c1 + 1, c1 + 1) .. B64:sub(c2 + 1, c2 + 1)
        if b then quad = quad .. B64:sub(c3 + 1, c3 + 1) else quad = quad .. "=" end
        if c then quad = quad .. B64:sub(c4 + 1, c4 + 1) else quad = quad .. "=" end
        out[#out + 1] = quad
        i = i + 3
    end
    return table.concat(out)
end

local function b64decode(s)
    s = s:gsub("[^%w%+/=]", "")
    local map = {}
    for i = 1, 64 do map[B64:sub(i, i)] = i - 1 end
    local out, buf, bits = {}, 0, 0
    for i = 1, #s do
        local ch = s:sub(i, i)
        if ch ~= "=" then
            local v = map[ch]
            if v then
                buf = buf * 64 + v
                bits = bits + 6
                if bits >= 8 then
                    bits = bits - 8
                    local byte = math.floor(buf / (2 ^ bits)) % 256
                    out[#out + 1] = string.char(byte)
                end
            end
        end
    end
    return table.concat(out)
end

function C.base64(rest, ctx)
    local opts, args = parse_val(ctx.argv, "so", "")
    local data
    if opts.s then
        data = tostring(opts.s)
    else
        local path = args[1]
        if not path then return "usage: " .. M.usage("base64") end
        data = read(path)
        if not data then return "base64: 读不到 " .. tostring(path) end
    end
    local result = opts.d and b64decode(data) or b64encode(data)
    if opts.o then
        local ok, err = write(opts.o, result)
        if not ok then return "base64: " .. tostring(err) end
        return string.format("wrote %d bytes -> %s", #result, opts.o)
    end
    if #result > 2048 then return result:sub(1, 2048) .. "\n... (截断，用 -o 落盘看全量)" end
    return result
end

function C.sha256sum(rest, ctx)
    local ok, sha = pcall(require, "sha256")
    if not ok then return "sha256sum: sha256 库缺失" end
    local opts, args = parse_val(ctx.argv, "s", "")
    if opts.s then return sha.sha256(tostring(opts.s)) .. "  (string)" end
    if #args == 0 then return "usage: " .. M.usage("sha256sum") end
    local rows = {}
    for _, path in ipairs(args) do
        local data, err = read(path)
        if not data then
            rows[#rows + 1] = "sha256sum: " .. tostring(err)
        else
            rows[#rows + 1] = sha.sha256(data) .. "  " .. path
        end
    end
    return table.concat(rows, "\n")
end

local function http_get(url, timeout)
    local ok, res = pcall(net.http, "GET", url, nil, nil, timeout or 15000)
    if not ok then return nil, tostring(res) end
    if type(res) ~= "table" then return nil, "空响应" end
    if res.status and res.status >= 400 then
        return nil, string.format("HTTP %s", tostring(res.status))
    end
    return res
end

function C.wget(rest, ctx)
    local opts, args = parse_val(ctx.argv, "oO", "")
    local url = args[1]
    if not url then return "usage: " .. M.usage("wget") end
    if not url:match("^https?://") then url = "http://" .. url end
    local target = opts.o or opts.O
    if not target then
        local name = basename(url:gsub("%?.*$", ""))
        if name == "" or name == "/" then name = "index.html" end
        target = "/data/" .. name
    end
    -- 走流式下载：不把整个文件塞进 Lua 字符串，也绕开 net.http 的 64KB 上限
    if net.download then
        local ok, res = pcall(net.download, url, target, 30000)
        if not ok then return "wget: " .. tostring(res) end
        if type(res) ~= "table" then return "wget: " .. tostring(res) end
        return string.format("HTTP %s  %s bytes -> %s", tostring(res.status), tostring(res.size), target)
    end
    local res, err = http_get(url)
    if not res then return "wget: " .. tostring(err) end
    local body = res.body or ""
    local ok, werr = write(target, body)
    if not ok then return "wget: " .. tostring(werr) end
    return string.format("HTTP %s  %s  %d bytes -> %s", tostring(res.status), M.human(#body), #body, target)
end

function C.curl(rest, ctx)
    local opts, args = parse_val(ctx.argv, "Xdo", "")
    local url = args[1]
    if not url then return "usage: " .. M.usage("curl") end
    if not url:match("^https?://") then url = "http://" .. url end
    local method = opts.X or (opts.d and "POST" or "GET")
    -- -o 落盘：只对 GET 用流式；带方法/带 body 的请求还是走 net.http
    if opts.o and method == "GET" and net.download then
        local ok, res = pcall(net.download, url, opts.o, 30000)
        if not ok then return "curl: " .. tostring(res) end
        if type(res) ~= "table" then return "curl: " .. tostring(res) end
        return string.format("HTTP %s  %s bytes -> %s", tostring(res.status), tostring(res.size), opts.o)
    end
    local ok, res = pcall(net.http, method, url, opts.d, nil, 15000)
    if not ok then return "curl: " .. tostring(res) end
    if type(res) ~= "table" then return "curl: 空响应" end
    local body = res.body or ""
    if opts.o then
        local wok, werr = write(opts.o, body)
        if not wok then return "curl: " .. tostring(werr) end
        return string.format("HTTP %s  %d bytes -> %s", tostring(res.status), #body, opts.o)
    end
    local head = string.format("HTTP %s  %d bytes", tostring(res.status), #body)
    if #body > 1500 then body = body:sub(1, 1500) .. "\n... (截断，用 -o 落盘)" end
    return head .. "\n" .. body
end

function C.which(rest, ctx)
    local name = ctx.argv[1]
    if not name then return "usage: " .. M.usage("which") end
    if sys.which then
        local ok, path = pcall(sys.which, name)
        if ok and path then return tostring(path) end
    end
    if exists("/runtime/tools/" .. name .. ".lua") then return "/runtime/tools/" .. name .. ".lua" end
    return "which: " .. name .. " not found"
end

function C.tree(rest, ctx)
    local opts, args = parse(ctx.argv, "d")
    local root = args[1] or "/runtime"
    local depth = tonumber(args[2]) or 2
    if depth > 5 then depth = 5 end
    local rows = { root }
    local dirs, files = 0, 0
    local function rec(path, prefix, d)
        if d > depth then return end
        local items = list(path)
        table.sort(items, function(a, b)
            local an = (type(a) == "table") and a.name or tostring(a)
            local bn = (type(b) == "table") and b.name or tostring(b)
            return an < bn
        end)
        local n = 0
        for _, it in ipairs(items) do
            local name = (type(it) == "table") and it.name or tostring(it)
            local kind = (type(it) == "table") and (it.type or "file") or "file"
            n = n + 1
            local last = (n == #items)
            local branch = last and "`-- " or "|-- "
            if kind == "dir" then
                dirs = dirs + 1
                if opts.d then
                    rows[#rows + 1] = prefix .. branch .. name
                else
                    rows[#rows + 1] = prefix .. branch .. name .. "/"
                    rec(join(path, name), prefix .. (last and "    " or "|   "), d + 1)
                end
            else
                files = files + 1
                rows[#rows + 1] = prefix .. branch .. name
            end
        end
    end
    if is_dir(root) then rec(root, "", 1) end
    rows[#rows + 1] = string.format("(%d dirs, %d files)", dirs, files)
    return table.concat(rows, "\n")
end

function C.find(rest, ctx)
    local _, args = parse(ctx.argv, "")
    local root = args[1] or "/runtime"
    local pat = args[2] or "*"
    local lp = glob_to_pattern(pat)
    local rows = {}
    local function rec(path, d)
        if d > 6 then return end
        for _, it in ipairs(list(path)) do
            local name = (type(it) == "table") and it.name or tostring(it)
            local kind = (type(it) == "table") and (it.type or "file") or "file"
            local full = join(path, name)
            if name:lower():find(lp, 1, false) then
                rows[#rows + 1] = full
            end
            if kind == "dir" then rec(full, d + 1) end
        end
    end
    if is_dir(root) then
        rec(root, 1)
    elseif exists(root) and basename(root):lower():find(lp) then
        rows[#rows + 1] = root
    end
    if #rows == 0 then return "(no match: " .. pat .. ")" end
    return table.concat(rows, "\n")
end

function C.uname(rest, ctx)
    local ok, info = pcall(sys.info)
    if not ok or type(info) ~= "table" then return "uname: sys.info 不可用" end
    return string.format("%s rev%d %d-core  lua %s  idf %s", tostring(info.chip_model),
        tonumber(info.revision) or 0, tonumber(info.cores) or 1, tostring(info.lua_version),
        tostring(info.idf_version or "?"))
end

local TOOL_TEMPLATE = [[-- /runtime/tools/%s.lua  —— 由 newtool 生成，改完即生效（不用重编译）
--
-- 让 agent 自己长命令：这个文件是"创作空间"的入口。
-- 想加通用逻辑，写进 /runtime/lib/sh.lua 或 coreutils.lua 更省事；
-- 想加一条命令，就在这个文件里改 run()。
local M = { name = "%s", usage = "%s" }

function M.run(rest, ctx)
    local a = ctx.argv or {}
    if #a == 0 or a[1] == "-h" then return "usage: " .. M.usage end

    -- ctx.out 立刻回显（走当前 Job 的输出缓冲）
    -- ctx.argv 是切好的参数；rest 是原始尾巴（含空格，适合整段文本）
    local text = table.concat(a, " ")
    ctx.out("%s: " .. text)
    -- 返回字符串会被打印；返回数字当退出码；两者都不做也行
    return 0
end

return M
]]

function C.newtool(rest, ctx)
    local name = ctx.argv[1]
    if not name then return "usage: " .. M.usage("newtool") end
    if not name:match("^[%w_%-]+$") then return "newtool: 名字只能是字母数字 _ -" end
    local path = "/runtime/tools/" .. name .. ".lua"
    if exists(path) then return "newtool: " .. path .. " 已存在，先 rm 掉或换个名字" end
    local usage = rest:match("^%S+%s*(.*)$")
    if not usage or usage == "" then usage = name .. " <args...>" end
    local body = string.format(TOOL_TEMPLATE, name, name, usage, name)
    local ok, err = write(path, body)
    if not ok then return "newtool: " .. tostring(err) end
    return string.format("created %s\n改完直接敲 %s 就能用（tools 表有缓存，敲 `tools` 可刷新索引）", path, name)
end

function C.sh(rest, ctx)
    local shell = rawget(_G, "agent_shell_api")
    if not shell or type(shell.run) ~= "function" then return "sh: shell 尚未就绪" end
    local opts, args = parse_val(ctx.argv, "e", "")
    local out = ctx.out
    if opts.e then
        local rc = 0
        for line in tostring(opts.e):gmatch("[^;\n]+") do
            local s = line:match("^%s*(.-)%s*$")
            if s ~= "" then
                local r = shell.run(s, out)
                if type(r) == "number" and r ~= 0 then rc = r end
            end
        end
        return rc
    end
    local path = args[1]
    if not path then return "usage: " .. M.usage("sh") end
    if not path:match("^/") then path = "/runtime/shell/" .. path end
    local data, err = read(path)
    if not data then return "sh: " .. tostring(err) end
    local rc, n = 0, 0
    for line in (data .. "\n"):gmatch("(.-)\n") do
        local s = line:gsub("\r$", ""):match("^%s*(.-)%s*$")
        if s ~= "" and s:sub(1, 1) ~= "#" then
            n = n + 1
            local r = shell.run(s, out)
            if type(r) == "number" and r ~= 0 then
                rc = r
                out(string.format("sh: %s line %d rc=%d", path, n, r))
                break
            end
        end
    end
    return rc
end

-- ---------------------------------------------------------------- 分发

function M.run(name, rest, ctx)
    local fn = C[name]
    if not fn then return "coreutils: 未实现命令 " .. tostring(name) end
    local ok, res = pcall(fn, rest, ctx)
    if not ok then return tostring(name) .. ": " .. tostring(res) end
    return res
end

function M.commands()
    local names = {}
    for k in pairs(C) do names[#names + 1] = k end
    table.sort(names)
    return names
end

return M
