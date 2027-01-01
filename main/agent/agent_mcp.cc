// agent_mcp.cc —— 把 agent 能力注册成一等公民的 MCP 工具
//
// 命名沿用设备自身的 self.* 前缀，模型看到的工具表里它就是设备的一部分：
//   self.agent.shell      执行一条 shell 命令（命令本身全部由 Lua 实现）
//   self.agent.exec       执行一段 Lua 代码，取返回值或报错
//   self.agent.skills     列出已装载的技能
//   self.agent.skill.run  运行某个技能
//   self.agent.mods       列出插件及运行状态
//   self.agent.mod        装载 / 运行 / 停止 / 重载插件
//   self.agent.fs_*       工作区文件读写与列表
//   self.agent.ui         往原生界面回显（状态、通知、气泡、表情）

#include <string>

#include "agent.h"
#include "agent_fs.h"
#include "agent_ui.h"
#include "mcp_server.h"

void RegisterV2McpTools();  // agent_v2_bindings.cc

namespace {

constexpr size_t kMaxReply = 6000;  // 回给模型的内容上限，避免撑爆上下文

std::string Clamp(std::string text) {
    if (text.size() <= kMaxReply) {
        return text;
    }
    text.resize(kMaxReply);
    text += "\n...(输出已截断)";
    return text;
}

}  // namespace

void Agent::RegisterMcpTools() {
    RegisterV2McpTools();  // v2: self.sys.boot / self.sys.prompt / self.sys.mem

    auto& server = McpServer::GetInstance();

    server.AddTool(
        "self.agent.shell",
        "在设备上执行一条 agent shell 命令并返回输出。这是设备自己的命令集"
        "（全部由设备上的 Lua 实现，可热更新），不是 Linux。先不带参数调用 help 可以看到全部命令。"
        "常用：ls /、cat <文件>、write <文件> <内容>、df、info、ps、gpio scan、gpio read <pin>、"
        "gpio write <pin> <0|1>、ping <host>、http <url>、dns <host>、ui status <文字>、"
        "skill ls、skill run <名字>、mod ls、mod run <名字>、mcp ls、mcp call <工具> <json>。",
        PropertyList(std::vector<Property>{Property("command", kPropertyTypeString),
                      Property("timeout_ms", kPropertyTypeInteger, 20000, 1000, 120000)}),
        [this](const PropertyList& properties) -> ToolResult {
            auto command = properties["command"].value<std::string>();
            int timeout = properties["timeout_ms"].value<int>();
            auto result = Shell(command, timeout);
            if (!result.ok) {
                return std::unexpected(result.error);
            }
            return Clamp(result.output.empty() ? "(no output)" : result.output);
        });

    server.AddTool(
        "self.agent.exec",
        "在设备的 Lua 运行时里直接执行一段 Lua 代码，返回它的返回值或报错。"
        "可用的全局能力：sys（系统信息/重启/延时/日志）、fs（工作区文件）、ui（界面回显）、"
        "gpio（引脚扫描/读写）、net（http/probe/dns）、mcp.call（同步调用设备上其它工具）、"
        "json（编解码）、self.skill / self.mod（已装载的技能与插件）。"
        "适合做组合操作或者临时逻辑；长期能力请写成 .skill.lua 放进 /skills。",
        PropertyList(std::vector<Property>{Property("code", kPropertyTypeString),
                      Property("timeout_ms", kPropertyTypeInteger, 20000, 1000, 120000)}),
        [this](const PropertyList& properties) -> ToolResult {
            auto code = properties["code"].value<std::string>();
            int timeout = properties["timeout_ms"].value<int>();
            auto result = Exec(code, timeout);
            if (!result.ok) {
                return std::unexpected(result.error);
            }
            return Clamp(result.output.empty() ? "(done)" : result.output);
        });

    server.AddTool(
        "self.agent.skills",
        "列出设备上已装载的技能（skill）。技能是放在 /skills/<名字>.skill.lua 的 Lua 组件，"
        "返回每个技能的名字、描述、版本。",
        PropertyList(),
        [this](const PropertyList&) -> ToolResult { return SkillsJson(); });

    server.AddTool(
        "self.agent.skill.run",
        "运行一个已装载的技能。name 是技能名（先用 self.agent.skills 查），"
        "args 是传给技能的 JSON 字符串参数，没有参数就留空。",
        PropertyList(std::vector<Property>{Property("name", kPropertyTypeString),
                      Property("args", kPropertyTypeString, "")}),
        [this](const PropertyList& properties) -> ToolResult {
            auto name = properties["name"].value<std::string>();
            auto args = properties["args"].value<std::string>();
            auto result = RunSkill(name, args);
            if (!result.ok) {
                return std::unexpected(result.error);
            }
            return Clamp(result.output);
        });

    server.AddTool(
        "self.agent.mods",
        "列出设备上的插件（mod）及其运行状态。插件可以重画界面并接管三个按键，权限比技能高。",
        PropertyList(),
        [this](const PropertyList&) -> ToolResult { return ModsJson(); });

    server.AddTool(
        "self.agent.mod",
        "管理插件：action 取 load（只装载）、run（装载并接管界面）、stop（停止接管并恢复原生界面）、"
        "reload（重新扫描 /mods）。插件默认禁止开机自启，需要编译期开关才会自启。",
        PropertyList(std::vector<Property>{Property("action", kPropertyTypeString),
                      Property("name", kPropertyTypeString, "")}),
        [this](const PropertyList& properties) -> ToolResult {
            auto action = properties["action"].value<std::string>();
            auto name = properties["name"].value<std::string>();
            auto result = ModAction(action, name);
            if (!result.ok) {
                return std::unexpected(result.error);
            }
            return Clamp(result.output.empty() ? "(done)" : result.output);
        });

    server.AddTool(
        "self.agent.fs_list",
        "列出设备工作区目录下的文件。路径相对于工作区根目录，例如 / 、/skills 、/mods 、/var。",
        PropertyList(std::vector<Property>{Property("path", kPropertyTypeString, "/")}),
        [](const PropertyList& properties) -> ToolResult {
            auto path = properties["path"].value<std::string>();
            auto items = AgentFs::GetInstance().List(path);
            if (items.empty()) {
                return std::string("(empty) ") + path;
            }
            std::string out;
            for (const auto& name : items) {
                out += name;
                out += "\n";
            }
            return Clamp(out);
        });

    server.AddTool(
        "self.agent.fs_read",
        "读取设备工作区里的一个文件（文本）。",
        PropertyList(std::vector<Property>{Property("path", kPropertyTypeString)}),
        [](const PropertyList& properties) -> ToolResult {
            auto path = properties["path"].value<std::string>();
            std::string data;
            if (!AgentFs::GetInstance().ReadFile(path, &data)) {
                return std::unexpected("cannot read " + path);
            }
            return Clamp(data);
        });

    server.AddTool(
        "self.agent.fs_write",
        "把内容写入设备工作区的一个文件（任意后缀，目录不存在会自动创建）。"
        "写 .skill.lua 到 /skills 或 .mod.lua 到 /mods 之后再 reload 就能扩展设备能力。",
        PropertyList(std::vector<Property>{Property("path", kPropertyTypeString),
                      Property("content", kPropertyTypeString)}),
        [](const PropertyList& properties) -> ToolResult {
            auto path = properties["path"].value<std::string>();
            auto content = properties["content"].value<std::string>();
            if (!AgentFs::GetInstance().WriteFile(path, content)) {
                return std::unexpected("write failed: " + path);
            }
            return "written " + std::to_string(content.size()) + " bytes to " + path;
        });

    server.AddTool(
        "self.agent.ui",
        "把 agent 的结果回显到设备原生界面。action 取 status（状态栏文字）、notify（弹出提示）、"
        "message（聊天气泡，role 为 assistant 或 user）、emotion（表情名）、clear（清空气泡）。",
        PropertyList(std::vector<Property>{Property("action", kPropertyTypeString),
                      Property("text", kPropertyTypeString, ""),
                      Property("role", kPropertyTypeString, "assistant")}),
        [](const PropertyList& properties) -> ToolResult {
            auto action = properties["action"].value<std::string>();
            auto text = properties["text"].value<std::string>();
            auto role = properties["role"].value<std::string>();

            auto& ui = AgentUI::GetInstance();
            if (action == "status") {
                ui.Status(text);
            } else if (action == "notify") {
                ui.Notify(text);
            } else if (action == "message") {
                ui.Message(role, text);
            } else if (action == "emotion") {
                if (!ui.Emotion(text)) {
                    return std::unexpected("unsupported emotion: " + text);
                }
            } else if (action == "clear") {
                ui.ClearMessages();
            } else {
                return std::unexpected("unknown action: " + action);
            }
            return std::string("ok");
        });
}
