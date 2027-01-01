# Agent 运行时（Lua on xiaozhi）

把小智从"会说话的设备"变成"能自己干活的设备"：固件里只烧进一个 Lua 运行时和少量原生能力，
之后所有系统命令、技能、插件都以 Lua 形式放在设备工作区里，**改完不用重新编译固件**。

```
        ┌──────────────────────────────────────────────┐
        │ 小智原生部分（UI / 语音 / MCP / 网络）         │
        │   Display  ── UI 回显 ─┐                      │
        │   McpServer ── 工具注册 ┤                      │
        │   Button   ── 按键角色 ─┤                      │
        └─────────────────────────┼──────────────────────┘
                                  │
        ┌─────────────────────────▼──────────────────────┐
        │ main/agent   （C++，负责"能做什么"）            │
        │   agent_fs    工作区（SPIFFS，沙箱在 /agent）   │
        │   agent_engine 单个 Lua 5.4 VM + 独立任务/队列  │
        │   agent_lua_api  sys/fs/ui/gpio/net/mcp/json 绑定│
        │   agent_ui   回显 + 画布接管 + 按键接管         │
        │   agent_mcp  self.agent.* 工具                  │
        └─────────────────────────┬──────────────────────┘
                                  │
        ┌─────────────────────────▼──────────────────────┐
        │ 工作区 /agent（Lua，负责"怎么做"，可热更新）     │
        │   /lib/agent_core.lua   组件装载、生命周期       │
        │   /lib/agent_shell.lua  全部系统命令             │
        │   /skills/*.skill.lua   技能                     │
        │   /mods/*.mod.lua       插件（可改 UI、接按键）   │
        └────────────────────────────────────────────────┘
```

## 为什么这样拆

- **UI 不重写**：固件侧只提供 `ui.status / notify / message / emotion` 这类回显接口，
  界面外观完全沿用原生 UI，AI 不去猜像素。插件要自定义界面时才走 `ui.begin()` 接管画布。
- **只烧一个 Lua**：命令、技能、插件全在文件系统里，升级逻辑等于"换个 .lua 文件"，
  只有新增原生能力时才需要重新编译。
- **一个 VM 一条任务**：所有 Lua 串行执行，不需要考虑锁；C 侧调用方用队列投递作业。
- **默认不给插件自启动**：插件能改界面和按键，开机自启最容易做出一开机就崩的死循环，
  所以默认禁止，只有编译期 `CONFIG_AGENT_MOD_ALLOW_AUTOSTART` 打开才允许。

## 编译

```bash
# 1. 工作区分区（16MB flash，assets 让出 1MB）
idf.py menuconfig
#   Partition Table -> Custom partition table CSV
#   -> partitions/v2/16m_agent.csv

# 2. Agent 参数
#   Agent (Lua runtime + shell)
#     Lua 堆内存上限        默认 512KB（无 PSRAM 的板子建议 128~192）
#     Lua 任务栈            默认 24KB
#     工作区分区标签        默认 "agent"
#     允许插件开机自启      默认关闭（开发者选项）

idf.py set-target esp32s3
idf.py build flash monitor
```

> 分区表没改也能跑：找不到 `agent` 分区时工作区自动降级为内存文件系统，
> 脚本照常执行，只是掉电后 `/skills`、`/mods` 里用户新增的东西会丢。

## 设备上的使用

对模型而言，这些能力就是 `self.*` 工具的一部分：

| 工具 | 用途 |
| --- | --- |
| `self.agent.shell` | 执行一条设备命令（`help` 看全部） |
| `self.agent.exec` | 直接跑一段 Lua，取返回值 |
| `self.agent.skills` / `self.agent.skill.run` | 列出 / 运行技能 |
| `self.agent.mods` / `self.agent.mod` | 列出 / 装载 / 运行 / 停止插件 |
| `self.agent.fs_list` / `fs_read` / `fs_write` | 工作区文件操作 |
| `self.agent.ui` | 把结果回显到原生界面 |

命令行里可以直接试：

```
help
ls /skills
gpio scan
ping www.baidu.com
skill ls
skill run sysmon
mod run console
ui status "agent 在线"
```

## 写一个技能

`/skills/<名字>.skill.lua`，返回一个 table：

```lua
return {
    name = "sysmon",
    description = "设备健康简报",
    boot = {},                      -- 开机要执行的 shell 命令（可选）
    run = function(args)
        return { ok = true, ... }
    end,
    deinit = function(self) end,    -- 卸载时清理（可选）
}
```

装载后挂在 `self.skill["sysmon"]`，模型通过 `self.agent.skill.run` 调用。

## 写一个插件

`/mods/<名字>.mod.lua`：

```lua
return {
    name = "console",
    autostart = false,              -- 只有编译期开关打开才可能自启
    render = function(ctx)          -- 接管整屏，5Hz 刷新
        ctx.fill(0x001018)
        ctx.text(6, 4, "AGENT", 0x8FE3FF)
    end,
    on_button = function(role, event)  -- role: inc/dec/confirm, event: click/down/up/long/double
        return true                     -- 返回 true 表示已消费，原生逻辑不执行
    end,
}
```

画布 API：`ctx.fill / pixel / rect / text`，尺寸在 `ctx.width / ctx.height`。

## 原生能力清单（Lua 侧）

| 全局表 | 能力 |
| --- | --- |
| `sys` | `log / reboot / delay / info / filesystem / mod_autostart_enabled` |
| `fs` | `read / write / append / list / exists / isdir / remove / mkdir / size` |
| `ui` | `status / notify / message / emotion / clear / begin / finish / fill / pixel / rect / text / flush / size / bind_button / unbind_button` |
| `gpio` | `mode / write / read / scan` |
| `net` | `http / probe / dns`（无网络时返回错误，不崩溃） |
| `mcp` | `list / call`（同步调用设备自身的工具） |
| `json` | `encode / decode` |

Lua 标准库全量保留：`string / table / math / coroutine / utf8 / io / os`。
其中 `io`、`os` 的文件操作按工作区路径解析；`os.execute` 这类需要进程 fork 的接口
在设备上不存在，调用会返回错误而不是 panic。

## 安全边界

- 文件访问统一走 `agent_fs` 的路径规范化：`..` 一律拒绝，只能落在 `/agent` 下。
- Lua 堆有硬上限，超限时脚本拿到 `not enough memory`，不会拖垮整机。
- 每次执行都有时间预算，靠 `lua_sethook` 的指令计数检查，跑飞的脚本会被打断并报错。
- 插件开机自启默认关闭；`mod run` 是显式动作，重启后自动回到原生界面。

## 已知限制（当前版本）

- 只有被 `SetRole("inc"/"dec"/"confirm")` 标记过的按键才能被插件接管，
  板级支持需要在对应 board 里补一行（参考 `boards/bread-compact-wifi`）。
- 画布用 RGB565 全屏缓冲（320×240 约 150KB），无 PSRAM 的板子会很紧张。
- 没有实现 `socket` 完整兼容层，网络能力以 `net.http / probe / dns` 提供。
- 远端 MCP（电脑侧能力）尚未接入，当前只做客户端侧。

## 构建验证记录（esp32s3）

本项目已在 ESP-IDF v6.0.2 + esp32s3 上完整编译通过（`idf.py build`，2297 个目标）：

```
Bootloader binary size 0x4120 bytes. 0x3ee0 bytes (49%) free.
xiaozhi.bin binary size 0x2c2640 bytes. Smallest app partition is 0x3f0000 bytes. 0x12d9c0 bytes (30%) free.
```

移植过程中踩到两个必须处理的坑，已在仓库内修好：

1. **`luaconf.h` 的 `long long` 判定**：ESP-IDF 的 newlib 在 C++ 模式下
   `__ISO_C_VISIBLE < 1999`，`<limits.h>` 不给 `LLONG_MAX`，`luaconf.h` 会
   `#error`。`main/agent/agent_engine.h` 在 include Lua 头之前补了
   `LLONG_MAX / LLONG_MIN / ULLONG_MAX`（取值与 newlib 一致），保证 `LUA_INTEGER`
   仍是 64 位整数。
2. **链接命令行超长**：引入 Lua 组件后链接命令超过 Windows 32767 字符上限，
   根 `CMakeLists.txt` 里设了 `CMAKE_NINJA_FORCE_RESPONSE_FILE ON`，
   让 ninja 用响应文件传参。

### 分区与工作区

默认 `sdkconfig` 已切到 `partitions/v2/16m_agent.csv`：

| 分区 | 偏移 | 大小 | 用途 |
| --- | --- | --- | --- |
| assets | 0x800000 | 7M | 表情/资源（原 16m.csv 为 8M） |
| agent | 0xF00000 | 1M | 挂到 `/agent`，Lua 工作区（SPIFFS） |

16MB Flash 的板子可以直接用；8MB 板子用 `partitions/v2/8m_agent.csv`。
分区不存在时运行时会自动降级到 512KB RAMFS，功能可用但掉电即失。

### 免重编译升级

系统代码全部在 `/lib`、`/skills`、`/mods` 里，升级只替换文件不需要重新烧写：

```
self.agent.shell  {"command": "skill reload"}     # 重新扫描 /skills
self.agent.shell  {"command": "mod reload"}       # 重新扫描 /mods
self.agent.shell  {"command": "require agent_shell"}  # 重新加载 /lib 里的模块
```

## 远端 MCP：把电脑当成设备的技能集

设备本身是 MCP server（模型调 `self.*`）。`/lib/mcp_remote.lua` 让设备同时当
MCP client：连上电脑上的 `xiaozhi-pc-mcp`，把对方的工具注册成本机的
`self.<前缀>.<工具>`。注册走的是运行时动态工具（`mcp.register`），handler 又回到
Lua，所以**加一个新工具 = 换一个 Lua 文件，不需要 OTA**。

```lua
-- 底层 API（通常用 shell 就够了）
local remote = require_lib("mcp_remote")
remote.add("pc", "http://192.168.1.10:7799/mcp", "令牌")   -- 登记，写 /var/remotes.json
remote.connect("pc")      -- initialize + tools/list + 注册成 self.pc.*
remote.call("pc", "pc.exec", { command = "whoami" })     -- 直连一次，不注册也行
remote.detach("pc")       -- 注销这组工具
remote.autoload()         -- agent_boot 会自动调用
```

shell 侧（模型更常用）：

```
remote add pc http://192.168.1.10:7799/mcp 令牌
remote connect pc
remote ls
remote call pc pc.exec {"command":"whoami"}
```

命名规则：远端 `pc.exec` → `self.pc.exec`；`pc.fs.read` → `self.pc.fs_read`
（点转下划线，避免与 `self.` 层级混淆）。

原版小智没有这套库，所以它不走设备侧挂载，直接把
`http://<电脑IP>:7799/mcp?token=<令牌>` 配成一个 HTTP MCP 接入点即可。

服务端本体单独成库：`xiaozhi-pc-mcp`（纯 Python 标准库，同一份非商业互惠许可证 1.0），
提供 `pc.exec / pc.fs.* / pc.sys.info / pc.proc.* / pc.screen.* / pc.clip.* / pc.open`。
