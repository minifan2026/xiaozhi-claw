# xiaozhi-claw

把小智（[xiaozhi-esp32](https://github.com/78/xiaozhi-esp32)）从"会说话的设备"改成"能自己干活的设备"：
固件里只烧进一个完整的 Lua 运行时和一层很薄的原生能力，**之后所有系统命令、技能、插件、提示词、屏幕适配都在设备上以 Lua 文件存在，改完不需要重新编译、不需要 OTA。**

> ⚠️ **代价先说清楚**：本分支把上游 OTA 升级路径让位给了自己的运行时分区，**上游 OTA 一升就把底座换掉，属于自废武功**。升级只能走本分支自带的 `upgrade` 工具（下载到 `/sys/staging` 再交由 `rt.ota_apply` 写入）。这是拿"便携与可扩展"换"官方升级"，请自行判断风险。
>
> 另外：**不要用 AI 生成 UI**。本方案坚持复用小智原生 UI，只给它加一条回显通道；插件想接管界面时，也是往原生控件上灌属性，而不是另画一套。

---

## 1. 它长什么样

```
┌────────────────────────────────────────────────────────────┐
│ 小智原生层（不改 UI）                                       │
│   Display ── UI 回显（状态 / 通知 / 气泡 / 表情）            │
│   McpServer ── 工具注册（self.agent.* / self.sys.*）         │
│   Button / 语音 / 网络 —— 原样保留                          │
└───────────────────────────┬────────────────────────────────┘
                            │
┌───────────────────────────▼────────────────────────────────┐
│ main/agent（C++，只负责"能做什么"）                          │
│   agent_fs      v1 虚拟工作区（SPIFFS，沙箱 /agent）         │
│   agent_runtime v2 三个真分区：/runtime /sys /data            │
│   agent_engine  单实例 Lua 5.4 VM + 独立任务/串行队列         │
│   agent_cache   Lua 编译缓存（.luac + 源码指纹）              │
│   agent_lua_api sys/fs/ui/gpio/net/mcp/json 绑定             │
│   agent_v2_bindings  sys.exec / rt.* / rt.fs / net.download  │
│   agent_mcp     self.agent.* 与 self.sys.* 工具               │
└───────────────────────────┬────────────────────────────────┘
                            │
┌───────────────────────────▼────────────────────────────────┐
│ /runtime（Lua，负责"怎么做"，可热更新）                      │
│   shell.lua            调度器（命令 = 工具文件）              │
│   tools/*.lua          一条命令一个文件，删文件即删命令        │
│   lib/*.lua            公共库（mcp_remote 等）               │
│   display/panel_*.lua  可选屏驱（自己画 canvas，默认不加载）  │
│   skills/*.skill.lua   技能 → self.skill.<名字>              │
│   mods/*.mod.lua       插件（默认禁止自启动）                 │
│   shell/*.lsh          行式脚本                              │
│   cache/*.luac         编译缓存                              │
└────────────────────────────────────────────────────────────┘
```

三层分工：**C++ 提供原子能力，Lua 提供一切策略，MCP 是唯一的对外通道。**

---

## 2. 分区布局

v2 用三个真实 SPIFFS 分区把"代码 / 系统 / 数据"分开，升级运行时不会碰到用户数据。

16MB（默认，`partitions/v3/16m_v2.csv`，随 `sdkconfig` 生效）：

| 分区 | 偏移 | 大小 | 用途 |
|---|---|---|---|
| `ota_0` / `ota_1` | 0x20000 / 0x410000 | 各 0x3f0000 | 固件 A/B |
| `assets` | 0x800000 | 0x200000 | 表情 / 字体资源 |
| `runtime` | 0xa00000 | 0x200000 | shell、工具、技能、插件、缓存 |
| `sys` | 0xc00000 | 0x100000 | 提示词、开机脚本、升级暂存 |
| `data` | 0xd00000 | 0x300000 | 记忆、历史、用户文件 |

8MB 板用 `partitions/v3/8m_v2.csv`（ota 各 0x1f0000，runtime 1M、sys/data 各 512K）。8MB 板的镜像容易顶到 app 分区上限，真放不下就再砍 assets。

`/ext` 留给 SD 卡，有计划但未实装。

---

## 3. agent shell：像 Linux shell，但命令全是 Lua

```lua
-- /runtime/tools/ping.lua 就是一个命令
return {
  name  = "ping",
  usage = "ping <host>[:port] [count]   (TCP/HTTP RTT)",
  run   = function(rest, ctx)
    ctx.out("...")          -- 输出进调用方捕获缓冲
    return 0                -- number 当退出码，string 当输出
  end,
}
```

- **命令 = 文件**：`/runtime/tools/<名字>.lua` 存在即命令存在，删文件即删命令，不需要重编译、不需要改调度器。
- **builtin 只有极少数**：`help / tools / exec / run / view / save / boot`。
- **兜底**：未命中的命令回落 v1 命令集（`mod / skill / net / mcp / remote` 等都还在），所以解耦是渐进的，不是断崖。
- **退出码**：工具返回 number 即退出码；未知命令 127；工具文件在、但内容坏（非表 / 缺 `run`）报 1 并说明原因，不会假装成旧命令跑掉。

常用命令：

| 命令 | 作用 |
|---|---|
| `help` | builtin + 所有工具及 usage |
| `tools` | 列出工具绝对路径 |
| `exec <路径.lua> [参数...]` | 按完整路径执行 Lua，返回其返回值；返回 function 时再调一次 |
| `run <名字\|路径> [参数...]` | `.lsh` 逐行跑；`.lua` 交给 `sys.exec` |
| `view <名字\|路径>` | 带行号看工具/脚本源码（提示词除外，见 §5） |
| `save <名字> <命令>` | 往 `.lsh` 追加一行 |
| `save -l` / `save -n <名字>` | 列出 / 新建（清空）脚本 |
| `boot` | 执行 `/sys/boot.lsh` 并写 `boot.done` |
| `ls` / `cat [-n]` | 走 `rt.fs`，直接读真 VFS |
| `mem add\|tail\|clear` | 本地环回记忆 |

### `.lsh` 行式脚本

放在 `/runtime/shell/`，随运行时分区一起整盘替换：

```text
# /runtime/shell/quick.lsh
ping example.com 2
mem add 开机连一下网络
```

空行与 `#` 开头跳过；逐行交给调度器本身执行；**某行非零退出码就停下并报 `名字:行号 rc=N`**，不会带着半截状态继续跑。

---

## 4. 开机自启：拉式回写，不是推送

设备没有向外的推送通道，MCP 只能被模型主动拉。所以开机命令不是"跑完自己上报"，而是：

1. `/sys/boot.lsh` 存在且 `/sys/boot.done` 不存在 → `rt.boot_pending()` 为真；
2. Agent 被唤醒后**必须主动调一次** `self.sys.boot`；
3. 这次调用才真正逐行执行 `boot.lsh`，把输出当工具返回值回写，然后写 `/sys/boot.done`（`ok/fail + 时间戳 + 行数`）；
4. 之后不再 pending，不会重复执行。

系统提示词里已写死这条硬规矩（"每次唤醒先调一次 `self.sys.boot`"），因为**提示词是这里的唯一保障**——C 侧只能标记 pending，喊不动模型。

---

## 5. 提示词是一个 Lua 文件，但 agent 读不到

`/sys/prompt.lua` 形式上是合法 Lua（`luac -p` 通过），内容在 `return [[ ... ]]` 里；C 侧只取 `[[ ]]` 之间的文本，不执行它。

- 保护：`rt.fs.list/read/write/append/remove/stat` 遇到 `/sys/prompt*` 一律拒绝且不列出；shell 的 `view` 也显式拒绝。
- 唯一取法：`self.sys.prompt`（渲染后的纯文本）。
- 结果：agent 可以"读到自己该怎么做事"，但**改不了也看不到源文件**，想改提示词只能走物理通道/串口/自建升级。

---

## 6. 本地环回记忆

设备侧的跨会话便签：`/data/mem/notes.jsonl`，每行 `ISO时间<TAB>文本`。

- 工具：`mem add <文本>` / `mem tail [n]` / `mem clear`
- 全局桥（给 MCP 用）：`__agent_mem_note` / `__agent_mem_tail` / `__agent_mem_clear`
- MCP：`self.sys.mem`（`action=add|tail|clear`，`n` 默认 10）

典型用法：让 agent 把上一步工具的结论 `mem add` 进去，下次开机 `self.sys.boot` 之后 `mem tail` 读回来——**这就是在没有服务端的情况下做"记忆"**。

---

## 7. Lua 编译缓存

`/runtime/cache/<名字>_<路径crc32>.luac`，文件头：

```
"XZC1" | src_crc32 | src_len | code_crc32 | code_len
```

命中条件：源码 crc 与长度都对上才用缓存；对不上就重新编译并覆盖。空间不足时**跳过缓存继续跑**（宁可慢，不能挂）。`rt.cache_stats()` / `rt.cache_purge()` / `rt.cache_stats` 可查可清。

---

## 7.1 标准库与移植过来的第三方库

Lua 5.4 的标准库是**全量**的：`base / coroutine / string（含 pack/unpack）/ table / math / io / os / utf8 / package / debug`。两个和桌面 Lua 不一样的地方是有意的：`os.exit`、`os.execute`、`io.popen` 都换成了"没有 `/bin/sh`"的桩，它们会明确报错而不是静默失败——设备上没有 shell 可起。

在此基础上另外挂了第三方库，分四类，用法跟桌面版一致（都是 `require`）：

| 类别 | 库 | 说明 |
| --- | --- | --- |
| 原生 C 移植 | `lpeg`（LPeg 1.1.0）、`zlib` | 直接编译进固件。`lpeg` 用于模式匹配，`zlib.compress/uncompress/deflate/inflate/crc32/adler32` 用于压缩与校验（单次上限 2 MB） |
| 纯 Lua 移植 | `dkjson`（2.5）、`re`（LPeg 的 re 语法）、`socket.url`、`socket.ltn12`、`socket.mime` | 原样搬进 `/runtime/lib`，可读可改 |
| 兼容层 | `json`、`lfs`、`struct`、`socket`、`socket.http`、`ssl`、`ssl.https` | 接口照上游，底层走设备自己的 `rt.*` / `net.*` |
| 不支持 | `luv`（要 libuv）、`socket.tcp/bind/listen/select/udp`（要裸 socket 核心） | 调用会明确报错并提示替代：`net.http` / `net.probe` / `net.dns` |

几个兼容层的具体取舍：

- `json` / `cjson` 是薄壳：有原生 cJSON 就用原生，否则回落到 `dkjson`；`json.null` 指向 `dkjson.null`。
- `lfs` 走 `rt.fs`，`attributes` 返回 `{mode="file"|"directory", size, modification, ...}`，`dir` 会给出 `.` / `..`；`chdir`、`setmode` 是空操作（返回 true），`link` 明确不支持。
- `struct` 直接转成 `string.pack/unpack`，格式串沿用上游写法，`pack` 支持第二参 offset、`unpack` 额外返回新 offset、变长字段的 `size` 返回 nil。
- `socket.http` 和 `ssl.https` 都映射到 `net.http`：`http.request(url[, body])` 或表形式 `{url=, method=, source=, headers=, sink=, timeout=, insecure=}`；`ssl` 的 `verify=="none"` 等价于 `insecure=true`。所以它们是"接口兼容 + 走设备 HTTP 栈"，不是真的自己开 TCP。
- HTTPS 走 IDF 的证书包（`esp_crt_bundle_attach`），系统时间由 OTA 校验时的服务端时间校准，所以证书有效期判断有依据；真要连自签证书的机器再用 `net.insecure(true)` 或 `insecure = true`。

自检：`libs` 命令会把上面这些逐个**真调用**一遍（不是只看 require 成不成功），开机日志里的 `libs 19/19` 就是同一个探活表。

上游出处与许可：LPeg (c) Roberto Ierusalimschy, MIT；dkjson (c) David Kolf, MIT；LuaSocket (c) Diego Nehab, MIT；luasec MIT；zlib (c) Jean-loup Gailly & Mark Adler, zlib license；`struct` 上游同为 MIT，此处是按 `string.pack` 重写。

---

## 8. 对外暴露的 MCP 工具

v1（沿用）：

```
self.agent.shell       执行一条 shell 命令
self.agent.exec        执行一段 Lua，取返回值或报错
self.agent.skills      列出技能 / self.agent.skill.run 运行技能
self.agent.mods        列出插件 / self.agent.mod 装载·运行·停止·重载
self.agent.fs_list|fs_read|fs_write   工作区文件
self.agent.ui          往原生 UI 回显
```

v2（新增）：

```
self.sys.boot          取回 /sys/boot.lsh 的执行结果（拉式，调用即 ack）
self.sys.prompt        取回系统提示词渲染结果
self.sys.mem           本地环回记忆：add / tail / clear
self.sys.push          传输/升级接口：把 Lua 或配置推进设备并落盘（见第 8.1 节）
```

### 8.1 传输 / 升级接口：东西怎么进设备

PC 端（`minifan2026/xiaozhi-claw-pc`）、网页、串口，任何能连 MCP 的客户端都能往设备里塞文件，落盘立刻生效：往 `/runtime/tools/` 放就是一条新 shell 命令，往 `/runtime/skills/`、`/runtime/shell/` 放就是新技能和新 `.lsh`。

两条路，判定完全一样：

```
MCP   self.sys.push    path / content(base64) / mode(overwrite|append) / tier(user)
Lua   sys.install(path, base64, append?)      外部推来的内容落盘
      sys.install_file(src, dst)              设备内搬运，例如 net.download 落到 /data/inbox
shell install <src> <dst>                     上面的命令行包装
```

写权限是硬边界，`self.sys.push` 和 `sys.install` 共用同一个 `DenyReason()`：

| 级别 | 路径 | 谁可以写 |
| --- | --- | --- |
| user | `/data/`、`/runtime/{user,tools,skills,mods,shell,cache}/` | agent 自己就能写，MCP 直接推 |
| system | `/sys/`（提示词、`boot.lsh`）、`/runtime/lib/`、`/runtime/core/`、`/runtime/display/`（屏幕适配）、`/runtime/shell.lua` 本体 | **只能人手动加**：烧写、串口、恢复模式 |

也就是说：**加工具、加技能、加脚本、加数据 —— 自动；改底座、改提示词、改 UI 适配、换内核 —— 人工。** 一次生成就能改掉底座这事儿太危险，不给模型这个口子。想动系统级，就把文件放进 `/data/inbox/`，自己走烧写或串口覆盖 `/sys` 对应分区。

---

## 9. 编译与烧录

环境（ESP-IDF v6.0.x + xtensa 15.2）：

```bat
rem build_fast.bat —— 增量编译，不删 build 目录
set IDF_TOOLS_PATH=C:\Espressif
set IDF_PYTHON_ENV_PATH=C:\Espressif\python_env\idf6.0_py3.11_env
set IDF_PATH=C:\Espressif\frameworks\esp-idf-v6.0.2
set XTENSA_BIN=C:\Espressif\tools\xtensa-esp-elf\esp-15.2.0_20251204\xtensa-esp-elf\bin
call export.bat
idf.py build
```

仓库里带了一份已经调好的 `sdkconfig.agent-claw`（上游 `.gitignore` 忽略 `sdkconfig`，所以它没叫这个名字）。第一次编译前把它复制成 `sdkconfig` 即可，省得一项项对：

```bat
copy /y sdkconfig.agent-claw sdkconfig
```

关键 `sdkconfig`：

```
CONFIG_PARTITION_TABLE_CUSTOM_FILENAME="partitions/v3/16m_v2.csv"
CONFIG_PARTITION_TABLE_FILENAME="partitions/v3/16m_v2.csv"
CONFIG_SPIFFS_MAX_PARTITIONS=4
CONFIG_AGENT_RUNTIME_PARTITION_LABEL="runtime"
CONFIG_AGENT_SYS_PARTITION_LABEL="sys"
CONFIG_AGENT_DATA_PARTITION_LABEL="data"
CONFIG_AGENT_CACHE_ENABLE=y
CONFIG_AGENT_CACHE_RESERVE_KB=48
CONFIG_AGENT_PROMPT_PATH="/sys/prompt.lua"
CONFIG_AGENT_DISABLE_UPSTREAM_OTA=y
```

烧录（16MB，S3）：

```powershell
python -m esptool --chip esp32s3 -b 460800 --before default-reset --after hard-reset write-flash `
  --flash-mode dio --flash-size 16MB --flash-freq 80m `
  0x0 build\bootloader\bootloader.bin 0x8000 build\partition_table\partition-table.bin `
  0xd000 build\ota_data_initial.bin 0x20000 build\xiaozhi.bin 0x800000 build\generated_assets.bin
```

改过 `main/agent/scripts/` 下的任何 Lua 之后，必须重跑一次内嵌生成器（把脚本编进固件当播种源）：

```bat
python tools\embed_scripts.py
```

---

## 10. 屏幕：没有"额外 UI"

屏幕默认完全归小智原生 UI，固件不往上面叠任何东西——没有状态条、没有占位框、没有三个按钮那一层。
早期版本那套"声明式布局 + 三键"已经整层删掉了（`ui.mount / ui.unmount / ui.active` 与
`/runtime/display/adapter.lua` 都不再存在）。

要用 Lua 画整屏，就自己开 canvas：

```lua
ui.size()                      → { width, height }        屏幕事实
ui.begin(w, h)                 → bool                     开画布（0 = 整屏）
ui.fill(0x0000)                铺底
ui.rect(x, y, w, h, 0xFFFF)    矩形
ui.text(x, y, "hi", 0xFFFF)    文字
ui.flush()                     推一帧
ui.finish()                    收工，回原生界面
```

想做"换屏不用重编译"，就把这套调用写进 `/runtime/display/panel_<w>x<h>.lua`（或 `/sys/panel_<w>x<h>.lua`），
`return { auto = true, apply = function() ... end }`；startup 只在它声明 `auto`（或 `/data/ui.mode` 写了
overlay）时才加载，否则一个像素都不多画。

shell 里看屏幕事实：

```
disp           面板摘要（尺寸 / 板型 / 色深 / 触摸）
disp panel     面板全部字段
disp size      只取 WxH
```

---

## 10.1 板外存储 /ext

SD 卡走 Kconfig，默认关闭（板子引脚没法猜）：

```
CONFIG_AGENT_EXT_SD_ENABLE=y
CONFIG_AGENT_EXT_SD_MOUNT_POINT="/ext"
CONFIG_AGENT_EXT_SD_CLK_PIN=xx
CONFIG_AGENT_EXT_SD_CMD_PIN=xx
CONFIG_AGENT_EXT_SD_D0_PIN=xx
```

挂上之后 `/ext` 就是个普通路径：`rt.fs`、`sys.install_file` 都能直接读写，任意后缀文件都能往那儿存；`rt.mounted("/ext")` 返回是否挂上。引脚填 -1 时跳过挂载并打一行 warning。

---

## 11. 现在能用 / 还没做

**已验证**

- 固件编译通过：`xiaozhi.bin` 3,147,328 字节（占 app 分区 0x3f0000 的 77%）。
- 上板实测（bread-compact-wifi / ESP32-S3 N16R8 / SSD1306 128×32，COM6）：`stdlib ok: 19 项`（含 lpeg、zlib）、`startup 1.6.0 | native(xiaozhi) 128x32 | libs 19/19 | crypto sha256=ok hmac=ok`。
- PC 侧语义测试 `tools/lua_host_v2.lua`（Lua 5.3 跑）35/35 通过：调度、删工具即删命令、坏工具识别、`view` 拒读提示词、`save/run/.lsh` 出错停、`boot` 拉式回写、`mem` 环回、`exec` 多值展开。
- 纯 Lua 移植层在主机侧做过语义冒烟：`dkjson`、`json`、`socket.url`、`ltn12`、`mime`、`lfs`（对 `rt.fs` 打桩）、`socket/ssl` 接口面。

**未验证（需要上板）**

- 三分区首次挂载与播种、`sys.exec`、`.lsh`、`self.sys.boot` 回写、`mem` 落盘。
- 8MB 板布局未实测。
- `lpeg` / `zlib` 的实测用法只在开机探活与 `libs` 命令里跑过小用例，复杂 pattern、大 buffer 压缩未压测。

**未实现**

- `luv`（需要 libuv）与裸 TCP（`socket.tcp/connect/select`）没有移植，走 `rt.*` / `net.*` / `mcp.*`。
- 服务端（MCP 互联、操控电脑的那一半）另开仓库：`xiaozhi-claw-pc`。

---

## 12. 许可

本项目随 **Non-Commercial Reciprocal License 1.0（非商业互惠许可证 1.0）** 发布，
版权持有人 `minifan2026`，全文见 `LICENSE`；PC 端 `xiaozhi-claw-pc` 使用同一份许可证。

- 不以任何形式盈利时，可自由使用、修改、部署、公开提供，开源闭源均可；组织内部使用不要求公开源码。
- 任何盈利行为（广告、付费下载、订阅、SaaS、云托管、客户交付、外包、OEM 白标等）须事先取得书面商业授权。
- 这不是 OSI 认可的开源许可证；上游 `xiaozhi-esp32`（MIT）等第三方组件的原始许可证见 `LICENSE-UPSTREAM`。

> **声明**：本项目的部分代码与文档由 AI 编程助手参与开发，已人工审阅并编译验证。

<!-- 注：本文件是 agent 运行时分支的总入口；docs/agent.md 是 v1 时代的详细设计留档。 -->

## 12. 多媒体的 Lua 绑定（v2.2）

MCU 只当搬运工，解码全放 PC 侧：设备上不跑 JPEG/PNG 解码器，也不合成乐谱。

- `audio.tone(freq, ms[, vol])` — 正弦音，直接喂 codec（跑自检时能听见"嘀"）。
- `audio.play(path)` — 播 16-bit PCM WAV（支持 16k/24k/44.1k，代码内部线性重采样到 codec 输出率）。WAV 就是 PD 里搬过来的文件。
- `audio.volume(0..100)` / `audio.info()` — 音量与当前采样率/通道。
- `ui.blit(path[, w, h])` — 整屏贴一张 RGB565 图。文件头 8 字节 `XZIM` + u16 w + u16 h，后面跟裸像素；不带头的裸裸数据就得自己给 `w h`。一次 memcpy + invalidate，没有逐像素的分块喷。

配套工具（shell 里直接敲）：

```
snd beep            # 1kHz 200ms
snd beep 440 500    # 指定频率/时长
snd play /data/a.wav
snd vol 70
snd info
snd off             # 音量归零

img show /data/a.xzim        # 尺寸取文件头
img show /data/a.raw 240 320 # 裸数据得自己给宽高
img off
img info
```

## 13. 首启自检（AGENT_SELFTEST_ENABLE，默认开）

第一次启动会在 MCP 全部注册完之后跑一遍 `/runtime/tools/selftest.lua`，从串口能看到：

```
agent: selftest begin
...  [ ok ] partition /runtime ...
...  [ ok ] disp.panel 128x32
...  [ ok ] sys.exec rc=0
...  [ ok ] ui.begin/fill/rect/flush/finish
...  [ ok ] audio.tone
...  [ ok ] mem note
agent: selftest end
```

跑完写 `/data/selftest.done`，之后不再自动跑（不然每次重启都"嘀"一声）。想再跑：shell 里敲 `selftest`，或者删掉那个文件再重启。关掉这个行为：menuconfig 里 `Agent runtime -> 首次启动跑一遍自检` 取消勾选。