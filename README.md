# XiaoZhi AI · Real-Time Voice & Multimodal AI Interaction System

(English | [中文](README_zh.md) | [日本語](README_ja.md))

[![GitHub Stars](https://img.shields.io/github/stars/78/xiaozhi-esp32?style=social)](https://github.com/78/xiaozhi-esp32/stargazers)
[![License: NCRL-1.0](https://img.shields.io/badge/License-NCRL--1.0-blue.svg)](LICENSE)

## Introduction

📖 [XiaoZhi AI Guides & Help](https://docs.xiaozhi.me/en/)

👉 [Human: Give AI a camera vs AI: Instantly finds out the owner hasn't washed hair for three days【bilibili】](https://www.bilibili.com/video/BV1bpjgzKEhd/)

👉 [Handcraft your AI girlfriend, beginner's guide【bilibili】](https://www.bilibili.com/video/BV1XnmFYLEJN/)

**XiaoZhi AI** is a real-time voice and multimodal AI interaction system for smart hardware, uniting hardware terminals, open communication protocols, the [xiaozhi.me](https://xiaozhi.me) cloud agent platform, and device/cloud MCP tooling. Through standardized open protocols ([MQTT + UDP](docs/mqtt-udp.md) encrypted audio streaming by default for production, and [WebSocket](docs/websocket.md) for development), devices connect to cloud real-time voice conversation, emotion-aware personas, speaker recognition, voice cloning, long-term memory, knowledge bases, and vision understanding—powering smart toys, desktop companion robots, smart home appliances, and wearables across ESP32 as well as SiFli, Quectel, Linux, and Android clients.

This repository ([78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32)) is the system's **official open-source ESP32-family hardware reference implementation and communication protocol specification repository**: the device handles offline wake-word detection, audio capture and device-side AEC, Opus coding, on-screen expressions, on-demand photo capture, and local peripheral MCP control, while the cloud handles speech/vision understanding, LLM generation, and external tool orchestration. Devices connect to [xiaozhi.me](https://xiaozhi.me) over the internet by default, or to custom backend servers via the open protocols documented here.

**What you can build:**

- Desktop voice assistants and companion robots with on-screen expressions
- Talking plush toys, storytellers, and other interactive toys, with Wi-Fi hotspot and [BluFi](docs/blufi.md) provisioning
- Realtime full-duplex voice interaction on AEC-capable hardware; see [Audio Service Architecture](main/audio/README.md) and [Audio Processing & Echo Cancellation](https://docs.xiaozhi.me/en/development/audio-and-aec.html)
- Local device control (volume, LEDs, motors/servos, GPIO, etc.) via device-side MCP, plus smart home control and external capabilities via cloud-side MCP

**Quick start:**

- **Haven't chosen a board yet** → [Choose hardware for XiaoZhi](https://docs.xiaozhi.me/en/hardware/choosing-hardware.html)
- **Already have a board** → [Find firmware by board and display variant](https://docs.xiaozhi.me/en/firmware/downloads.html)
- **Connecting your own server** → View communication protocols ([MQTT + UDP](docs/mqtt-udp.md) production default · [WebSocket](docs/websocket.md) development & debugging · [OTA](docs/ota.md))

## Recent Updates

- The project now requires ESP-IDF v6.0.1 or later. [ESP-IDF `release/v6.1`](https://github.com/espressif/esp-idf/tree/release/v6.1) is the recommended SDK branch. ESP-IDF 5.x is no longer supported. See the [latest release page](https://github.com/78/xiaozhi-esp32/releases/latest) for the current prebuilt firmware download list; ESP32-S31 builds require IDF 6.1 or later.
- MQTT and BluFi cryptographic code has migrated to PSA Crypto. IDF 6 component splits and third-party dependency compatibility have also been addressed.
- Audio pipeline concurrency, MQTT/UDP packet validation, and release-matrix selection have been hardened.
- ESP32-P4 Rev1 and Rev3 are both supported on IDF 6 with ESP-SR 2.4.7.

### Features Implemented

- Wi-Fi, wired Ethernet, USB RNDIS, and ML307/EC801E or NT26 Cat.1 4G networking; supported boards can switch between Wi-Fi and 4G
- Offline voice wake-up with [ESP-SR](https://github.com/espressif/esp-sr), including customizable wake words
- Two communication transports: [MQTT + UDP](docs/mqtt-udp.md) (default for production deployments) and [WebSocket](docs/websocket.md) (primarily for development and debugging)
- Opus audio streaming with conventional streaming ASR + LLM + TTS pipelines and Realtime end-to-end voice models; AEC-capable hardware supports realtime full-duplex interaction
- Speaker recognition, identifies the current speaker [3D Speaker](https://github.com/modelscope/3D-Speaker)
- OLED / LCD displays with emoji and rich expression support, plus camera vision input on supported boards
- Battery display and power management
- 41 interface languages, with localized voice prompts where available and English fallback
- ESP32, ESP32-C3, ESP32-C5, ESP32-C6, ESP32-S3, ESP32-S31, and ESP32-P4 chip platforms
- Wi-Fi provisioning through hotspot or BluFi
- Device-side MCP for device control (Speaker, LED, Servo, GPIO, etc.)
- Cloud-side MCP to extend large model capabilities (smart home control, PC desktop operation, knowledge search, email, etc.)
- Customizable wake words, fonts, emojis, and chat backgrounds with online web-based editing ([Custom Assets Generator](https://github.com/78/xiaozhi-assets-generator))

<img src="docs/mcp-based-graph.jpg" alt="Control everything via MCP" width="320">

## Hardware

### Supported Development Boards (Partial List)

For the prebuilt firmware download list, see the [latest release page](https://github.com/78/xiaozhi-esp32/releases/latest) and [Find Supported Boards and Variants](https://docs.xiaozhi.me/en/hardware/supported-boards.html). To check the audio input format of each board, see [docs/audio-codec-input-audit.md](docs/audio-codec-input-audit.md).

- <a href="https://oshwhub.com/li-chuang-kai-fa-ban/li-chuang-shi-zhan-pai-esp32-s3-kai-fa-ban" target="_blank" title="LiChuang ESP32-S3 Development Board">LiChuang ESP32-S3 Development Board</a>
- <a href="https://github.com/espressif/esp-box" target="_blank" title="Espressif ESP32-S3-BOX-3">Espressif ESP32-S3-BOX-3</a>
- <a href="https://docs.m5stack.com/zh_CN/core/CoreS3" target="_blank" title="M5Stack CoreS3">M5Stack CoreS3</a>
- <a href="https://docs.m5stack.com/en/atom/Atomic%20Echo%20Base" target="_blank" title="AtomS3R + Echo Base">M5Stack AtomS3R + Echo Base</a>
- <a href="https://gf.bilibili.com/item/detail/1108782064" target="_blank" title="Magic Button 2.4">Magic Button 2.4</a>
- <a href="https://www.waveshare.net/shop/ESP32-S3-Touch-AMOLED-1.8.htm" target="_blank" title="Waveshare ESP32-S3-Touch-AMOLED-1.8">Waveshare ESP32-S3-Touch-AMOLED-1.8</a>
- <a href="https://github.com/Xinyuan-LilyGO/T-Circle-S3" target="_blank" title="LILYGO T-Circle-S3">LILYGO T-Circle-S3</a>
- <a href="https://oshwhub.com/tenclass01/xmini_c3" target="_blank" title="XiaGe Mini C3">XiaGe Mini C3</a>
- <a href="https://oshwhub.com/movecall/cuican-ai-pendant-lights-up-y" target="_blank" title="Movecall CuiCan ESP32S3">CuiCan AI Pendant</a>
- <a href="https://github.com/WMnologo/xingzhi-ai" target="_blank" title="WMnologo-Xingzhi-1.54">WMnologo-Xingzhi-1.54TFT</a>
- <a href="https://www.seeedstudio.com/SenseCAP-Watcher-W1-A-p-5979.html" target="_blank" title="SenseCAP Watcher">SenseCAP Watcher</a>
- <a href="https://www.bilibili.com/video/BV1BHJtz6E2S/" target="_blank" title="ESP-HI Low Cost Robot Dog">ESP-HI Low Cost Robot Dog</a>

<div style="display: flex; justify-content: space-between;">
  <a href="docs/v1/lichuang-s3.jpg" target="_blank" title="LiChuang ESP32-S3 Development Board">
    <img src="docs/v1/lichuang-s3.jpg" width="240" />
  </a>
  <a href="docs/v1/espbox3.jpg" target="_blank" title="Espressif ESP32-S3-BOX3">
    <img src="docs/v1/espbox3.jpg" width="240" />
  </a>
  <a href="docs/v1/m5cores3.jpg" target="_blank" title="M5Stack CoreS3">
    <img src="docs/v1/m5cores3.jpg" width="240" />
  </a>
  <a href="docs/v1/atoms3r.jpg" target="_blank" title="AtomS3R + Echo Base">
    <img src="docs/v1/atoms3r.jpg" width="240" />
  </a>
  <a href="docs/v1/magiclick.jpg" target="_blank" title="Magic Button 2.4">
    <img src="docs/v1/magiclick.jpg" width="240" />
  </a>
  <a href="docs/v1/waveshare.jpg" target="_blank" title="Waveshare ESP32-S3-Touch-AMOLED-1.8">
    <img src="docs/v1/waveshare.jpg" width="240" />
  </a>
  <a href="docs/v1/lilygo-t-circle-s3.jpg" target="_blank" title="LILYGO T-Circle-S3">
    <img src="docs/v1/lilygo-t-circle-s3.jpg" width="240" />
  </a>
  <a href="docs/v1/xmini-c3.jpg" target="_blank" title="XiaGe Mini C3">
    <img src="docs/v1/xmini-c3.jpg" width="240" />
  </a>
  <a href="docs/v1/movecall-cuican-esp32s3.jpg" target="_blank" title="CuiCan">
    <img src="docs/v1/movecall-cuican-esp32s3.jpg" width="240" />
  </a>
  <a href="docs/v1/wmnologo_xingzhi_1.54.jpg" target="_blank" title="WMnologo-Xingzhi-1.54">
    <img src="docs/v1/wmnologo_xingzhi_1.54.jpg" width="240" />
  </a>
  <a href="docs/v1/sensecap_watcher.jpg" target="_blank" title="SenseCAP Watcher">
    <img src="docs/v1/sensecap_watcher.jpg" width="240" />
  </a>
  <a href="docs/v1/esp-hi.jpg" target="_blank" title="ESP-HI Low Cost Robot Dog">
    <img src="docs/v1/esp-hi.jpg" width="240" />
  </a>
</div>

### Breadboard DIY Practice

Follow the step-by-step breadboard tutorial:

👉 [ESP32-S3 Breadboard Tutorial](https://docs.xiaozhi.me/en/hardware/breadboard-esp32-s3.html)

Breadboard demo:

![Breadboard Demo](docs/v1/wiring2.jpg)

## Software

### Firmware Flashing

For beginners, it is recommended to use the firmware that can be flashed without setting up a development environment.

The firmware connects to the official [xiaozhi.me](https://xiaozhi.me) server by default. Personal users can register an account to use the Qwen real-time model for free.

👉 [Beginner's Firmware Flashing Guide](https://docs.xiaozhi.me/en/firmware/flashing.html)

### Development Environment

- Cursor or VSCode
- Install the ESP-IDF plugin. The minimum SDK is [ESP-IDF v6.0.1](https://github.com/espressif/esp-idf/releases/tag/v6.0.1); [ESP-IDF `release/v6.1`](https://github.com/espressif/esp-idf/tree/release/v6.1) is recommended. ESP-IDF 5.x is not supported.
- Linux is better than Windows for faster compilation and fewer driver issues
- This project uses Google C++ code style, please ensure compliance when submitting code

Use the `release/v6.1` branch rather than the `v6.1` release tag: an ESP32-C3 Wi-Fi initialization failure with that tag is reported in [#2344](https://github.com/78/xiaozhi-esp32/issues/2344). After switching SDK revisions, run `git submodule update --init --recursive` in the ESP-IDF directory, source its `export.sh`, and run `idf.py fullclean` in this project before rebuilding.

### Developer Documentation

- [Custom Board Guide](docs/custom-board.md) - How to adapt and add custom development boards for XiaoZhi AI
- [Audio Service Architecture](main/audio/README.md) - Device-side audio pipeline, `AfeAudioEngine` / `LiteAudioEngine`, and input layouts
- [Board Audio Input Channel Audit](docs/audio-codec-input-audit.md) - Per-board microphone and playback reference (`M` / `MR`) codec configuration audit
- [OTA Configuration, Activation, and Firmware Updates](docs/ota.md) - Device bootstrap HTTP API and protocol capability reporting
- [MQTT + UDP Hybrid Communication Protocol](docs/mqtt-udp.md) - Default production control and encrypted audio streaming transport
- [MQTT + UDP Connectivity Probe Extension](docs/mqtt-udp-probe.md) - Client-initiated authenticated UDP reachability probing (`udp_probe`)
- [WebSocket Communication Protocol](docs/websocket.md) - Communication protocol specification primarily for development and debugging
- [MCP Protocol IoT Control Usage](docs/mcp-usage.md) - Controlling IoT peripherals and external tools via MCP
- [MCP Protocol Interaction Flow](docs/mcp-protocol.md) - Device-side MCP message flow and implementation details
- [Dynamic Text Glyph Push Extension](docs/glyph-push.md) - On-demand delivery of missing bitmap glyphs from server to device (`glyph_push`)
- [Asynchronous Voice Notifications](docs/notify.md) - One-way idle-state voice playback and timed subtitles (`notify`)
- [BluFi BLE Provisioning Guide](docs/blufi.md) - Enabling and using BLE-based Wi-Fi provisioning
- [Custom Assets Partition Guide](docs/custom-assets.md) - `assets` SPIFFS partition layout and flashing behavior

## Large Model Configuration

If you already have a XiaoZhi AI chatbot device and have connected to the official server, you can log in to the [xiaozhi.me](https://xiaozhi.me) console for configuration.

👉 [Backend Operation Video Tutorial (Old Interface)](https://www.bilibili.com/video/BV1jUCUY2EKM/)

## Related Open Source Projects

For server deployment on personal computers, refer to the following open-source projects:

The following projects are independently maintained by community developers for learning and exchange purposes only.

- [xinnan-tech/xiaozhi-esp32-server](https://github.com/xinnan-tech/xiaozhi-esp32-server) Python server
- [joey-zhou/xiaozhi-esp32-server-java](https://github.com/joey-zhou/xiaozhi-esp32-server-java) Java server
- [AnimeAIChat/xiaozhi-server-go](https://github.com/AnimeAIChat/xiaozhi-server-go) Golang server
- [hackers365/xiaozhi-esp32-server-golang](https://github.com/hackers365/xiaozhi-esp32-server-golang) Golang server

Other client projects using the XiaoZhi communication protocol:

- [huangjunsen0406/py-xiaozhi](https://github.com/huangjunsen0406/py-xiaozhi) Python client
- [TOM88812/xiaozhi-android-client](https://github.com/TOM88812/xiaozhi-android-client) Android client
- [100askTeam/xiaozhi-linux](https://github.com/100askTeam/xiaozhi-linux) Linux client by 100ask
- [78/xiaozhi-sf32](https://github.com/78/xiaozhi-sf32) Bluetooth chip firmware by SiFli
- [QuecPython/solution-xiaozhiAI](https://github.com/QuecPython/solution-xiaozhiAI) QuecPython firmware by Quectel

Official documentation & custom assets tools:

- [78/xiaozhi-docs](https://github.com/78/xiaozhi-docs) Official tutorials and documentation source repository ([docs.xiaozhi.me](https://docs.xiaozhi.me/en/))
- [78/xiaozhi-assets-generator](https://github.com/78/xiaozhi-assets-generator) Custom Assets Generator (wake words, fonts, emojis, backgrounds)

## About the Project

This is an open-source ESP32 project, released under the MIT license, allowing anyone to use it for free, including for commercial purposes.

We hope this project helps everyone understand AI hardware development and apply rapidly evolving large language models to real hardware devices.

If you have any ideas or suggestions, please feel free to raise Issues or join our [Discord](https://discord.gg/C759fGMBcZ) or QQ group: 1139262059

## Star History

If XiaoZhi is helpful to you, feel free to click Star at the top right of this page.

<a href="https://star-history.com/#78/xiaozhi-esp32&Date">
 <picture>
   <source media="(prefers-color-scheme: dark)" srcset="https://api.star-history.com/svg?repos=78/xiaozhi-esp32&type=Date&theme=dark" />
   <source media="(prefers-color-scheme: light)" srcset="https://api.star-history.com/svg?repos=78/xiaozhi-esp32&type=Date" />
   <img alt="Star History Chart" src="https://api.star-history.com/svg?repos=78/xiaozhi-esp32&type=Date" />
 </picture>
</a>

---

## Branch note: Agent runtime (added in this repository)

This branch keeps all upstream capabilities and adds a **device-side Lua agent runtime**:

- the firmware only carries a Lua 5.4 runtime plus a few native capabilities
  (`sys / fs / ui / gpio / net / mcp / json`);
- all system commands, skills and mods live as Lua files in the device workspace `/agent`,
  so changing them **does not require reflashing**;
- a mod may repaint the UI and take over the increase / decrease / confirm buttons,
  and is never auto-started by default (compile-time switch is the only exception);
- design, Kconfig switches and component specs: [docs/agent.md](docs/agent.md).

### 标准库（v2.4.0 起全量可用）

固件启动时 `luaL_openlibs` 打开全部标准库，再把路径和"设备没有 /bin/sh"这两件事对齐：

| 库 | 状态 | 说明 |
| --- | --- | --- |
| `base` | 可用 | 含 `load` / `loadfile` / `dofile` / `require` / `collectgarbage` |
| `coroutine` | 可用 | `create/resume/yield/status/wrap/close` |
| `string` | 可用 | 含 `format/gmatch/gsub/pack/unpack/packsize`（5.4 二进制打包同样可用） |
| `table` | 可用 | 含 `sort/move/pack/unpack/concat` |
| `math` | 可用 | 含 `tointeger/maxinteger/ult/随机数` |
| `utf8` | 可用 | `char/codes/codepoint/len/offset`，设备上直接用中文没问题 |
| `io` | 可用 | `open/read/write/lines` 走 VFS，能直接读写 `/data`、`/runtime`；`popen/tmpfile` 返回 nil + 原因 |
| `os` | 可用 | `time/date/clock/difftime/remove/rename`；`execute/exit` 明确返回"设备无 shell" |
| `package` | 可用 | `package.path` 预置 `/runtime/lib`、`/runtime/mod`、`/data/lib`，`require` 直接找本地文件 |
| `debug` | 可用 | `getinfo/getlocal/sethook/traceback` 等 |

开机日志会打印一行 `stdlib ok: ...`，并首次开机跑一遍**真调用**体检（`string.pack`、`utf8`、
`coroutine` 协程、`io` 落盘、`os.date`、`require` 路径…），结果写到 `/data/libcheck.txt`；
shell 里也能随时敲 `libs` 复检。全过的样子：

```
AgentLua: stdlib ok: string,utf8,package,table,base,debug,math,io,coroutine,os
AgentStartup: startup 1.4.0 | ... | libs 10/10 | crypto sha256=ok hmac=ok | libcheck all pass | shell ok/35l
```

### 原生模块（v2.4.0 起）

- `net.http(url, method, body, headers, timeout)` 与 `net.http(method, url, ...)` 两种写法都收，支持 `HEAD`
- `net.probe(host, port, timeout)` → `{ok=, ms=, port=}`，lwIP TCP 连接测 RTT；`net.dns(host)` 解析
- `shell` 里 `ping <host>[:port] [count]`：依次探 80/443/53，打印每个 seq 的毫秒数与命中端口
- `gpio.mode/write/read/scan` 之外新增 `gpio.toggle/pulse/adc`，并给了一个 `gpio` 工具：
  `gpio scan` / `gpio read 4` / `gpio high 4` / `gpio low 4` / `gpio toggle 4` / `gpio pulse 4 20000` / `gpio blink 4 3` / `gpio adc 0`

### 联网与 GPIO 的坑（v2.7.2 修掉的部分）

- `net.probe` 以前是**阻塞 connect**，连一个不通的地址会把 agent 线程卡死，整机看起来"发呆"
  直到看门狗复位。现在走 `O_NONBLOCK + select + SO_ERROR`，超时就返回。
- `net.download` 以前**没挂证书包**，只要是 https 就必失败。现在挂 `esp_crt_bundle`，
  并支持第 4 个 opts 表：`net.download(url, target, timeout, {insecure=,timeout=,headers={...}})`
  （`headers` 可以是任意请求头，传入即 `esp_http_client_set_header`）。
- 所有网络 API 前置 `NetReady()`：没连上 WiFi 直接返回 `network down：设备还没连上 WiFi`，
  不再阻塞。`net.http` 超时上限收到 20s。
- `curl/wget` 以前走 `net.http`（body 上限 64KB、且要整包进 Lua 字符串），大文件必然截断。
  现在优先 `net.download` 流式落盘，落盘目标默认是 `/data`。
- `gpio`：S3 上 22-25 不存在、26-32 被 flash/PSRAM 占用，以前 `write` 会"返回成功但没效果"，
  现在返回 `nil, "引脚 22 不存在…"` 这样的双返回值。`mode` 支持
  `out / out_od / in / in_pullup / in_pulldown`；`write/toggle/pulse` 会自动置输出方向；
  ADC 按 `ch 0-9 = ADC1`、`ch 10-19 = ADC2` 划分并复用 unit（不再每次新建）。
- 小智内置的短提示音（"滴"）默认静音：`sys.cue(false)` 永久关、`sys.cue(true)` 恢复，
  只掐提示音，对话语音不受影响。开关落在 `/data/cue.txt`。
- 自带一个手动巡检命令 `caps [pin]`：验引脚合法性、读写回环、dns/https、分区余量。
  **故意不放进开机流程** —— 写 GPIO 会动到正在给屏/音频用的 I2C 脚，开机自检容易把总线搞死。

### 互联：把一块裸板当远程 GPIO 扩展（v2.7.2 起）

协议是**一行文本 UDP**（默认 8899），不开 HTTP server，免得跟 Lua 单线程抢锁：

```
发现：广播 XZD                        → 节点回  XZN <name> <port> <chip>
命令：XZ1 <token> <op> <args...>      → 回      OK ... / ERR ...
op:   i(info)  m(pin mode)  w(pin 0|1)  r(pin)  t(toggle)  p(pin us)  a(adc ch)
```

密钥取 `/data/node.key` > `/data/node.conf` 的 `key=` > 默认 `xiaozhi`；发现包不校验密钥，
只暴露"这里有个节点"。

裸板那一头，烧 **node 专用镜像**（`build_node.bat`，`sdkconfig.node` 里开了
`CONFIG_NODE_DEFAULT_ON`）——它首次启动会自动写 `/data/node.conf`（`mode=on`）并起节点服务。
屏幕有没有都无所谓，屏初始化失败只是一条 warning。

控制那头（正常小智固件）在 shell 里：

```
node list                # 广播发现，列出 name/ip/port/chip
node 192.168.1.23 info
node 192.168.1.23 high 4 # 远程把 pin4 拉高
node 192.168.1.23 read 4
node 192.168.1.23 adc 0
node serve on 8899       # 让这台也当节点（可选）
```

对应 Lua API：`net.discover([timeout_ms],[port])`、`net.node_call(ip, body, [port], [timeout_ms])`，
以及 `/runtime/lib/node.lua`（`node.key/frame/call/discover/serve`）。
两台都要在同一 WiFi 下；广播发现依赖同一网段。

### 接 PC（签名调用，密钥不上线）

设备侧带纯 Lua 的 SHA-256/HMAC（`/runtime/lib/sha256.lua`，启动时用标准测试向量自检），
所以只要在 shell 里填一次地址和密钥：

```
pcmcp set http://192.168.1.10:7799/mcp <部署脚本打印的密钥>
pcmcp health
pcmcp tools
pcmcp call pc.exec {"command":"whoami"}
```

之后每个请求都带 `X-XZ-Ts / X-XZ-Nonce / X-XZ-Sign`，链路上只有签名没有密钥。
PC 端见 [minifan2026/xiaozhi-claw-pc](https://github.com/minifan2026/xiaozhi-claw-pc)，
双击 `deploy.bat`（或 `bash deploy.sh`）一键起服务并打印这两个值。

### shell：单用户版 busybox（v2.5.0 起）

命令实现只有一份（`/runtime/lib/coreutils.lua`），`/runtime/tools/<name>.lua` 只是四行转发，
所以**删一个文件就等于删一条命令**，改实现只改一个地方。`help` 列出的就是当前可用的全集：

| 类别 | 命令 |
| --- | --- |
| 文件 | `ls` `cat` `cp` `mv` `rm` `mkdir` `touch` `stat` `tree` `find` `du` `df` |
| 文本 | `echo` `head` `tail` `wc` `grep` `sort` `uniq` `cut` |
| 编解码 | `hexdump` `base64` `sha256sum` |
| 系统 | `date` `uptime` `uname` `sleep` `which` `exec` `run` `view` `save` `boot` |
| 网络 | `ping` `wget` `curl` |
| 硬件 | `gpio` `disp` `img` `snd` `mem` `caps` |
| Agent | `pcmcp` `libs` `selftest` `install` `upgrade` `newtool` `sh` `node` |

给 agent 留的两个创作入口：

- `newtool <name>` —— 直接在 `/runtime/tools/<name>.lua` 生成骨架（模板里写清 `ctx.out`、
  `ctx.argv`、返回值的语义），写完 `exec` 里就能用，不用动固件；
- `sh <file.lsh>` / `sh -e "cmd;cmd"` —— 脚本化：`.lsh` 文件逐行跑，某行非 0 就停在那一行并报行号。
  `/runtime/shell/smoke.lsh` 就是自带的例子（首次开机自动跑一次，结果写 `/data/shellcheck.txt`）。

> 系统级（`/sys/*`、`/runtime/lib`、`/runtime/core`、`/runtime/display` 适配、`shell.lua` 本体、
> 屏幕驱动）不在这个范围内：能改 UI 的高级操作**永远**要人手动烧写，agent 自己只能写
> `/data` 和 `/runtime/{user,tools,skills,mods,shell,cache}`。

### 脚本播种策略（`/runtime` vs `/sys`）

- `/runtime`（工具、lib、display、shell.lua）：每次开机按内容指纹比对。指纹清单里记的是
  **我们上次写进去的那份** —— 内容变了且没被改过，就覆盖；名单外（老固件遗留）先备份到
  `/runtime/cache/seed_backup/` 再覆盖；用户手改过的**永远保留**。
- `/sys`（提示词、`startup.lua`）：固件持有，内容不一致直接覆盖，agent 不可读不可写。

### License and AI involvement

- this repository as a whole is released under the **Non-Commercial Reciprocal
  License 1.0** (see `LICENSE`, copyright holder `minifan2026`) — source-visible,
  non-commercial, reciprocal; it is not an OSI-approved open source license;
- upstream `xiaozhi-esp32` code keeps its original **MIT** license
  (see `LICENSE-UPSTREAM`), and this license does not weaken those rights;
- the bundled Lua interpreter is MIT (Lua.org, PUC-Rio);
- the PC-side companion `xiaozhi-claw-pc` is released under the same license.

> **Note: the agent extension in this repository (Lua runtime integration and bindings,
> agent shell, skill / mod framework, UI echo and takeover, documentation) was produced
> with the help of an AI coding assistant, reviewed by a human and verified by building
> the firmware.** This statement is recorded to keep provenance clear for future
> maintenance; the extension is provided "AS IS" under the Non-Commercial Reciprocal
> License 1.0, without warranty.
