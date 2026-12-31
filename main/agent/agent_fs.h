// agent_fs.h —— Agent 工作区文件系统
//
// 工作区是一个独立的 SPIFFS 分区（Kconfig: AGENT_WS_PARTITION_LABEL，默认 "agent"），
// 挂载到 /agent。若目标板没有这个分区（例如还没改分区表），自动降级成
// 内存文件系统（RAMFS），功能一致、掉电即失，保证固件在任何板子上都能跑起来。
//
// 所有对外路径都是"虚拟路径"：以 '/' 开头，不允许 ".." 越界，
// 内部统一映射到 /agent 前缀下，因此 Lua 里拿不到系统内部路径。

#pragma once

#include <cstddef>
#include <map>
#include <mutex>
#include <string>
#include <vector>

class AgentFs {
public:
    static AgentFs& GetInstance();

    // 挂载工作区，幂等。返回 true 表示有持久化分区，false 表示降级为 RAMFS。
    bool Mount();
    bool IsPersistent() const { return persistent_; }
    const char* Root() const { return "/agent"; }

    // 把 Lua/脚本给的路径规范化成内部路径；非法返回空串。
    std::string Resolve(const std::string& virtual_path) const;

    bool Exists(const std::string& virtual_path);
    bool IsDir(const std::string& virtual_path);
    bool ReadFile(const std::string& virtual_path, std::string* out);
    bool WriteFile(const std::string& virtual_path, const std::string& data);
    bool AppendFile(const std::string& virtual_path, const std::string& data);
    bool Remove(const std::string& virtual_path);
    bool Mkdir(const std::string& virtual_path);
    // 递归创建目录，路径形如 "/skills"
    bool Mkdirs(const std::string& virtual_path);
    // 列出目录下的条目名（不含路径、不含 "." ".."），已排序
    std::vector<std::string> List(const std::string& virtual_path);
    size_t Size(const std::string& virtual_path);
    // 分区容量信息（RAMFS 时返回已用/上限）
    void Usage(size_t* used, size_t* total);

private:
    AgentFs() = default;
    std::string FullPath(const std::string& virtual_path) const;

    bool persistent_ = false;
    bool mounted_ = false;
    std::mutex mutex_;
    // RAMFS 后备存储
    std::map<std::string, std::string> ram_files_;
    std::map<std::string, bool> ram_dirs_;
    size_t ram_used_ = 0;
};
