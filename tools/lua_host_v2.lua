-- 设备侧 runtime 的 PC 侧语义测试（Lua 5.3/5.4 都能跑）
-- 目的：在没上板前把 shell 调度、.lsh、view/save/run、/sys 开机自启、mem 环回、legacy 兜底跑通
local pass, fail = 0, 0
local function ok(cond, name, extra)
  if cond then pass = pass + 1 print("  PASS " .. name)
  else fail = fail + 1 print("  FAIL " .. name .. (extra and ("  << " .. tostring(extra)) or "")) end
end

-- ---------------------------------------------------------------- 假文件系统
local FS = {}       -- path -> content(string) | true(dir)
local function mkdirp(p) local acc = "" for seg in p:gmatch("[^/]+") do acc = acc .. "/" .. seg ; if FS[acc] == nil then FS[acc] = true end end end
local function w(p, s) mkdirp(p:match("^(.*)/[^/]+$") or "/") FS[p] = s end

local function dir_of(p)
  local t = {}
  local prefix = p == "/" and "/" or (p .. "/")
  for k, v in pairs(FS) do
    if k:sub(1, #prefix) == prefix then
      local rest = k:sub(#prefix + 1)
      if rest ~= "" and not rest:find("/", 1, true) then
        t[#t + 1] = { name = rest, type = (v == true and "dir" or "file"), size = (v == true and 0 or #v) }
      end
    end
  end
  table.sort(t, function(a, b) return a.name < b.name end)
  return t
end

local NOW = 0
sys = {
  millis = function() NOW = NOW + 7 return NOW end,
  which = function(name)
    if type(name) ~= "string" or name == "" then return nil end
    local p = "/runtime/tools/" .. name .. ".lua"
    if FS[p] then return p end
    return nil
  end,
  tools = function()
    local t = {}
    for k in pairs(FS) do
      local n = k:match("^/runtime/tools/(.+)%.lua$")
      if n then t[#t + 1] = n end
    end
    table.sort(t) return t
  end,
  -- 设备上 sys.exec 是"按路径执行 Lua 并返回其返回值"，这里用 load 等价模拟
  exec = function(path, ...)
    local src = FS[path]
    if type(src) ~= "string" then error(path .. ": no such file", 0) end
    local fn, err = load(src, "@" .. path)
    if not fn then error(err, 0) end
    return fn(...)   -- 与设备一致：直接把参数交给 chunk
  end,
}

net = { http = function(method, url) return { status = 200, url = url } end }

rt = {
  fs = {
    exists = function(p) return FS[p] ~= nil end,
    list = function(p) if FS[p] == nil then error(p .. ": not found", 0) end return dir_of(p) end,
    read = function(p) local v = FS[p] if type(v) ~= "string" then error(p .. ": not a file", 0) end return v end,
    write = function(p, s) w(p, s) return #s end,
    append = function(p, s) w(p, (FS[p] or "") .. s) return #s end,
    mkdir = function(p) mkdirp(p) return true end,
    remove = function(p) FS[p] = nil return true end,
    stat = function(p) local v = FS[p] if v == nil then return nil end return { type = (v == true and "dir" or "file"), size = (v == true and 0 or #v) } end,
  },
  boot_pending = function() return FS["/sys/boot.lsh"] ~= nil and FS["/sys/boot.done"] == nil end,
  space = function() return { total = 2 * 1024 * 1024, used = 0 } end,
}
-- 保护路径：设备上 rt.fs 会拒绝 /sys/prompt*
local raw_read, raw_write, raw_list = rt.fs.read, rt.fs.write, rt.fs.list
local function protected(p) return type(p) == "string" and p:find("/sys/prompt", 1, true) ~= nil end
rt.fs.read = function(p) if protected(p) then error("/sys/prompt: protected", 0) end return raw_read(p) end
rt.fs.write = function(p, s) if protected(p) then error("/sys/prompt: protected", 0) end return raw_write(p, s) end
rt.fs.list = function(p) if protected(p) then error("/sys/prompt: protected", 0) end return raw_list(p) end

-- v1 遗留命令集（真机上是 agent_core.lua 里的 agent_shell）
_G.agent_shell = function(line) return "legacy:" .. line end

-- 装上被播种的脚本
for _, d in ipairs({ "/runtime/tools", "/runtime/display", "/runtime/shell", "/data/mem" }) do mkdirp(d) end
local files = { "ping", "ls", "cat", "upgrade", "disp", "mem" }
for _, n in ipairs(files) do w("/runtime/tools/" .. n .. ".lua", io.open("runtime/tools/" .. n .. ".lua"):read("a")) end
w("/runtime/display/adapter.lua", io.open("runtime/display/adapter.lua"):read("a"))
w("/sys/prompt.lua", "return [[SECRET-PROMPT]]")

local M = assert(loadfile("runtime/shell.lua"))()
local function run(line) return M.capture(line) end

print("== 1. 调度与工具发现")
ok(_G.agent_shell_api == M, "agent_shell_api 暴露")
ok(type(_G.agent_shell_entry) == "function", "agent_shell 被改成 entry 函数")
local txt = run("help")
ok(txt:find("ping", 1, true) and txt:find("mem", 1, true), "help 列出 tools", txt)
local t2 = run("tools")
ok(t2:find("/runtime/tools/ping.lua", 1, true) ~= nil, "tools 打印绝对路径")

print("== 2. 工具执行 / 返回值语义")
local o = run("ping example.com 2")
ok(o:find("PING", 1, true) and o:find("2/2 ok", 1, true), "ping 走通 net.http 桩", o)
local c, rc = run("no_such_cmd_xyz")
ok(rc == 0 and c:find("legacy:no_such_cmd_xyz", 1, true), "未知命令回落 v1 legacy", c)
local cc, rc2 = run("cat /nope.txt")
ok(rc2 == 0 and cc:find("cat:", 1, true), "cat 缺文件报错文本", cc)
w("/data/hello.txt", "line1\nline2\n")
local cn = run("cat -n /data/hello.txt")
ok(cn:find("   1  line1", 1, true) ~= nil, "cat -n 带行号", cn)

print("== 3. 删工具 = 删命令")
FS["/runtime/tools/cat.lua"] = nil
M.reload()
local _, rc3 = run("cat /data/hello.txt")
ok(rc3 == 0, "删除后 cat 不再命中工具（回落 legacy）")
ok(sys.which("cat") == nil, "sys.which 也不再返回 cat")
w("/runtime/tools/cat.lua", io.open("runtime/tools/cat.lua"):read("a")); M.reload()

print("== 4. 坏工具识别")
w("/runtime/tools/bad.lua", "return 42\n")
local b = run("bad")
ok(b:find("bad tool", 1, true) ~= nil, "非表返回值报 bad tool", b)
w("/runtime/tools/bad2.lua", "return { name='bad2' }\n")
local b2 = run("bad2")
ok(b2:find("missing run", 1, true) ~= nil, "缺 run 报 missing run", b2)
w("/runtime/tools/boom.lua", "return { name='boom', run=function() error('kaput') end }\n")
local b3, rc4 = run("boom")
ok(b3:find("kaput", 1, true) ~= nil and rc4 == 1, "运行期错误 → rc=1", b3 .. " rc=" .. tostring(rc4))

print("== 5. view / save / run(.lsh)")
local v = run("view ping")
ok(v:find("1  ", 1, true) ~= nil and v:find("ping.lua", 1, true) ~= nil, "view 带行号看工具源码")
local vp = run("view /sys/prompt.lua")
ok(vp:find("受保护", 1, true) ~= nil, "view 拒绝读取提示词", vp)
local sv = run("save quick whistle")
ok(sv:find("appended", 1, true) ~= nil, "save 追加一行")
run("save quick mem add hello-from-lsh")
local ls1 = run("save -l")
ok(ls1:find("quick.lsh", 1, true) ~= nil, "save -l 列出脚本", ls1)
local rr = run("run quick")
ok(rr:find("[1] whistle", 1, true) ~= nil and rr:find("done, 2 lines", 1, true) ~= nil, "run 逐行执行 .lsh", rr)
local mt = run("mem tail 5")
ok(mt:find("hello-from-lsh", 1, true) ~= nil, ".lsh 里 mem add 生效", mt)
w("/runtime/shell/fail.lsh", "ping a 1\nexec /nope.lua\nmem add never\n")
local fr = run("run fail")
ok(fr:find("rc=%d+") ~= nil and fr:find("rc=0", 1, true) == nil, ".lsh 遇错停并报 rc", fr)
local mt2 = run("mem tail 5")
ok(mt2:find("never", 1, true) == nil, ".lsh 出错后续行不执行")
w("/runtime/shell/plain.lua", "return 'plain-ok'\n")
ok(run("run plain"):find("plain-ok", 1, true) ~= nil, "run 目标为 .lua 时走 sys.exec")

print("== 6. /sys 开机自启（拉式）")
ok(_G.agent_sys_boot ~= nil, "agent_sys_boot 全局桥存在")
w("/sys/boot.lsh", "# 开机自启\nmem add boot-ran\n")
ok(rt.boot_pending() == true, "有 boot.lsh 且无 boot.done → pending")
local bo = run("boot")
ok(bo:find("boot.lsh executed", 1, true) ~= nil, "boot 执行并回显", bo)
ok(FS["/sys/boot.done"] ~= nil and FS["/sys/boot.done"]:find("ok", 1, true) ~= nil, "boot.done 写好")
ok(rt.boot_pending() == false, "ack 后不再 pending")
ok(run("boot"):find("already acked", 1, true) ~= nil, "二次 boot 报 acked")
ok(run("mem tail 3"):find("boot-ran", 1, true) ~= nil, "开机命令副作用生效")

print("== 7. 本地环回记忆")
ok(_G.__agent_mem_note("v2 记一条") ~= nil, "__agent_mem_note 可用")
ok(_G.__agent_mem_tail(3):find("v2 记一条", 1, true) ~= nil, "__agent_mem_tail 读回")
ok(_G.__agent_mem_clear() == "memory cleared", "__agent_mem_clear")
ok(_G.__agent_mem_tail(3) == "(empty memory)", "清空后为空")

print("== 8. exec builtin + 多值展开")
w("/runtime/shell/argdump.lua", "return function(...) local t={...} return 'argc='..#t end\n")
local eo = run("exec /runtime/shell/argdump.lua a b c")
ok(eo:find("argc=3", 1, true) ~= nil, "exec 展开多参数（三元陷阱回归）", eo)
local te = run("exec /runtime/tools/mem.lua")
ok(te:find("empty memory", 1, true) ~= nil or te:find("memory", 1, true) ~= nil, "exec 对工具表自动 run 一次", te)

print("")
print(string.format("=== %d passed, %d failed ===", pass, fail))
os.exit(fail == 0 and 0 or 1)
