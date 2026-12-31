-- lua_host_test.lua —— 在电脑上用假环境跑设备侧 Lua（不需要硬件）
--
-- 覆盖 mcp_remote 的关键逻辑：工具命名、参数 schema 映射、注册/注销、调用。
-- 用法：lua tools/lua_host_test.lua
-- 注意：这是"逻辑沙盘"，用桩替换 fs / net / mcp / json，不验证真机行为。

local SCRIPT = "main/agent/scripts/mcp_remote.lua"

-- ---------- 桩 ----------

local files = {}
fs = {
    read = function(path) return files[path] end,
    write = function(path, data) files[path] = data return true end,
}

sys = { log = function() end }

local last_request = nil
local pending = {}
net = {
    http = function(url, method, body, headers, timeout)
        last_request = last_request or {}
        last_request.url, last_request.method = url, method
        last_request.body, last_request.headers = body, headers
        local canned = table.remove(pending, 1)
        if canned == nil then
            return nil, "no canned response"
        end
        return { status = 200, body = canned }
    end,
}

json = {
    encode = function(value)
        last_request = last_request or {}
        last_request.encoded = value
        return "ENCODED"
    end,
    decode = function(text)
        local value = pending_decode[text]
        if value == nil then
            return nil
        end
        return value
    end,
}
pending_decode = {}

local registered = {}
local unregistered = {}
mcp = {
    register = function(name, spec) registered[name] = spec return true end,
    unregister = function(name) unregistered[name] = true return true end,
}

AGENT_CORE = {
    version = "test",
    register_mcp = function(name, spec) registered[name] = spec return true end,
    unregister_mcp = function(name) unregistered[name] = true return true end,
}

-- ---------- 用例 ----------

local failures = 0
local function check(name, ok, detail)
    print(string.format("[%s] %s%s", ok and "PASS" or "FAIL", name,
        detail and (" :: " .. tostring(detail)) or ""))
    if not ok then failures = failures + 1 end
end

local remote = dofile(SCRIPT)

remote.add("pc", "http://127.0.0.1:7799/mcp", "s3cret")
check("add 保存状态", files["/var/remotes.json"] ~= nil)

-- 模拟服务端应答：initialize -> tools/list
pending_decode["INIT"] = { result = { protocolVersion = "2025-06-18" } }
pending_decode["TOOLS"] = {
  result = { tools = {
        {
            name = "pc.exec",
            description = "执行命令",
            inputSchema = {
                type = "object",
                properties = {
                    command = { type = "string" },
                    timeout = { type = "number" },
                    cwd = { type = "string" },
                },
                required = { "command" },
            },
        },
        { name = "pc.fs.read", description = "读文件", inputSchema = { type = "object", properties = { path = { type = "string" } }, required = { "path" } } },
        { name = "pc.screen.shot", description = "截屏", inputSchema = { type = "object", properties = {} } },
    } },
}
pending_decode[""] = { result = {} }
pending = { "INIT", "", "TOOLS" }

local names, err = remote.connect("pc")
check("connect 成功", names ~= nil, err)
table.sort(names or {})
local got = table.concat(names or {}, ",")
check("工具命名（去掉前缀、点转下划线）",
    got == "self.pc.exec,self.pc.fs_read,self.pc.screen_shot", got)

check("token 拼进 URL", last_request.url == "http://127.0.0.1:7799/mcp?token=s3cret",
    last_request.url)
check("请求头带 Content-Type", last_request.headers["Content-Type"] == "application/json")

local exec_spec = registered["self.pc.exec"]
check("exec 已注册", exec_spec ~= nil)
local param_names = {}
for _, p in ipairs(exec_spec.params or {}) do
    param_names[#param_names + 1] = p.name .. ":" .. p.type
end
table.sort(param_names)
check("参数映射（必填不给默认）",
    table.concat(param_names, ",") == "command:string,cwd:string,timeout:number",
    table.concat(param_names, ","))

-- 调用工具：模拟 tools/call 的应答
pending_decode["CALL"] = {
    result = { content = { { type = "text", text = "hello from pc" } }, isError = false },
}
pending = { "CALL" }
local text, call_err = remote.call("pc", "pc.exec", { command = "echo hi" })
check("remote.call 拿到文本", text == "hello from pc", call_err or text)
check("tools/call 报文正确",
    last_request.encoded and last_request.encoded.method == "tools/call"
    and last_request.encoded.params.name == "pc.exec")

-- 错误应答
pending_decode["ERR"] = { result = { content = { { type = "text", text = "命令超时" } }, isError = true } }
pending = { "ERR" }
local failed, fail_err = remote.call("pc", "pc.exec", { command = "sleep 99" })
check("isError 转成失败", failed == nil and fail_err == "命令超时", tostring(fail_err))

-- detach 清掉注册
local count = remote.detach("pc")
check("detach 注销三个工具", count == 3 and unregistered["self.pc.exec"], count)
check("detach 幂等", remote.detach("pc") == 0)

-- 未注册前缀
local _, missing = remote.call("nope", "pc.exec", {})
check("未知前缀报错", missing and missing:find("no such remote", 1, true) ~= nil, missing)

print()
if failures > 0 then
    print(string.format("%d 项失败", failures))
    os.exit(1)
end
print("全部通过")
