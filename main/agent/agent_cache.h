#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

// 必须经 agent_engine.h 引入 lua 头：它先补 LLONG_MAX，否则 luaconf.h 会 #error
#include "agent_engine.h"

namespace agent {
namespace cache {

struct Stats {
    int hits = 0;
    int misses = 0;
    int stored = 0;
    int skipped_no_space = 0;
    int bypass = 0;
};

void Configure(bool enable, size_t reserve_bytes);
void Purge();
int PushChunk(lua_State* L, const std::string& path, std::string* err);
int PushSource(lua_State* L, const char* chunkname, const char* src, size_t len, std::string* err);
uint32_t Crc32(const void* data, size_t len);
Stats GetStats();

}  // namespace cache
}  // namespace agent
