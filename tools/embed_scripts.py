#!/usr/bin/env python3
"""把 main/agent/scripts/ 下的 Lua 文件内嵌成 C++ 字符串。

为什么不用 idf 的 EMBED_FILES：符号名受路径拼接规则影响，跨 IDF 版本容易踩坑；
这里显式生成一个 .cc，符号名由我们自己定，构建行为完全可预测。

用法：
    python tools/embed_scripts.py
（改动 scripts/ 里的 Lua 后必须重新跑一次，否则固件里还是旧脚本）
"""

from __future__ import annotations

import pathlib
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
SCRIPTS = ROOT / "main" / "agent" / "scripts"
OUTPUT = ROOT / "main" / "agent" / "agent_scripts.cc"

# 文件路径 -> C++ 符号名
MAPPING = {
    "agent_core.lua": "kAgentCoreLua",
    "agent_shell.lua": "kAgentShellLua",
    "mcp_remote.lua": "kMcpRemoteLua",
    "skills/sysmon.skill.lua": "kSkillSysmonLua",
    "mods/console.mod.lua": "kModConsoleLua",
    # ---- v2 运行时：播种进 /runtime 分区 ----
    "runtime/shell.lua": "kRuntimeShellLua",
    "runtime/tools/ping.lua": "kToolPingLua",
    "runtime/tools/ls.lua": "kToolLsLua",
    "runtime/tools/cat.lua": "kToolCatLua",
    "runtime/tools/upgrade.lua": "kToolUpgradeLua",
    "runtime/tools/disp.lua": "kToolDispLua",
    "runtime/tools/mem.lua": "kToolMemLua",
    "runtime/tools/install.lua": "kToolInstallLua",
    "runtime/tools/snd.lua": "kToolSndLua",
    "runtime/tools/img.lua": "kToolImgLua",
    "runtime/tools/selftest.lua": "kToolSelftestLua",
    "runtime/tools/gpio.lua": "kToolGpioLua",
    "runtime/tools/libs.lua": "kToolLibsLua",
    "runtime/tools/pcmcp.lua": "kToolPcmcpLua",
    "runtime/lib/sha256.lua": "kLibSha256Lua",
    "runtime/lib/pcmcp.lua": "kLibPcmcpLua",
    "runtime/lib/coreutils.lua": "kLibCoreutilsLua",
    "runtime/lib/node.lua": "kLibNodeLua",
    "runtime/tools/node.lua": "kToolNodeLua",
    "runtime/tools/caps.lua": "kToolCapsLua",
    "runtime/lib/dkjson.lua": "kLibDkjsonLua",
    "runtime/lib/json.lua": "kLibJsonLua",
    "runtime/lib/lfs.lua": "kLibLfsLua",
    "runtime/lib/struct.lua": "kLibStructLua",
    "runtime/lib/re.lua": "kLibReLua",
    "runtime/lib/socket.lua": "kLibSocketLua",
    "runtime/lib/socket/http.lua": "kLibSocketHttpLua",
    "runtime/lib/socket/url.lua": "kLibSocketUrlLua",
    "runtime/lib/socket/ltn12.lua": "kLibSocketLtn12Lua",
    "runtime/lib/socket/mime.lua": "kLibSocketMimeLua",
    "runtime/lib/ssl.lua": "kLibSslLua",
    "runtime/lib/ssl/https.lua": "kLibSslHttpsLua",
    "runtime/shell/smoke.lsh": "kShellSmokeLsh",
    "runtime/tools/echo.lua": "kToolEchoLua",
    "runtime/tools/cp.lua": "kToolCpLua",
    "runtime/tools/mv.lua": "kToolMvLua",
    "runtime/tools/rm.lua": "kToolRmLua",
    "runtime/tools/mkdir.lua": "kToolMkdirLua",
    "runtime/tools/touch.lua": "kToolTouchLua",
    "runtime/tools/stat.lua": "kToolStatLua",
    "runtime/tools/head.lua": "kToolHeadLua",
    "runtime/tools/tail.lua": "kToolTailLua",
    "runtime/tools/wc.lua": "kToolWcLua",
    "runtime/tools/grep.lua": "kToolGrepLua",
    "runtime/tools/sort.lua": "kToolSortLua",
    "runtime/tools/uniq.lua": "kToolUniqLua",
    "runtime/tools/cut.lua": "kToolCutLua",
    "runtime/tools/df.lua": "kToolDfLua",
    "runtime/tools/du.lua": "kToolDuLua",
    "runtime/tools/date.lua": "kToolDateLua",
    "runtime/tools/uptime.lua": "kToolUptimeLua",
    "runtime/tools/sleep.lua": "kToolSleepLua",
    "runtime/tools/hexdump.lua": "kToolHexdumpLua",
    "runtime/tools/base64.lua": "kToolBase64Lua",
    "runtime/tools/sha256sum.lua": "kToolSha256sumLua",
    "runtime/tools/wget.lua": "kToolWgetLua",
    "runtime/tools/curl.lua": "kToolCurlLua",
    "runtime/tools/which.lua": "kToolWhichLua",
    "runtime/tools/tree.lua": "kToolTreeLua",
    "runtime/tools/find.lua": "kToolFindLua",
    "runtime/tools/uname.lua": "kToolUnameLua",
    "runtime/tools/newtool.lua": "kToolNewtoolLua",
    "runtime/tools/sh.lua": "kToolShLua",
    "sys/prompt.lua": "kSysPromptLua",
    "sys/startup.lua": "kSysStartupLua",
}

HEADER = """// 本文件由 tools/embed_scripts.py 自动生成，请勿手工修改。
// 源文件在 main/agent/scripts/ 下。

#include "agent_scripts.h"

"""


def main() -> int:
    parts = [HEADER]
    for relative, symbol in MAPPING.items():
        path = SCRIPTS / relative
        if not path.is_file():
            print(f"missing script: {path}", file=sys.stderr)
            return 1
        content = path.read_text(encoding="utf-8")
        if ")LUA" in content:
            print(f"script contains raw-string terminator: {path}", file=sys.stderr)
            return 1
        if not content.endswith("\n"):
            content += "\n"
        parts.append(f"const char {symbol}[] = R\"LUA({content})LUA\";\n")
        parts.append(f"const size_t {symbol}Len = sizeof({symbol}) - 1;\n\n")

    OUTPUT.write_text("".join(parts), encoding="utf-8", newline="\n")
    print(f"wrote {OUTPUT} ({OUTPUT.stat().st_size} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
