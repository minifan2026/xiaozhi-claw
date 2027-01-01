#include "agent_cache.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_log.h"

#include "agent_runtime.h"

extern "C" {
#include "lauxlib.h"
}

namespace agent {
namespace cache {

static const char* TAG = "agent_cache";

#pragma pack(push, 1)
struct CacheHeader {
    char magic[4];  // "XZC1"
    uint32_t src_crc;
    uint32_t src_len;
    uint32_t code_crc;
    uint32_t code_len;
};
#pragma pack(pop)

static bool s_enabled = true;
static size_t s_reserve = 48 * 1024;
static Stats s_stats;

uint32_t Crc32(const void* data, size_t len) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
            table[i] = c;
        }
        init = true;
    }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

void Configure(bool enable, size_t reserve_bytes) {
    s_enabled = enable;
    if (reserve_bytes > 0) s_reserve = reserve_bytes;
}

Stats GetStats() { return s_stats; }

static bool ReadWholeFile(const std::string& path, std::string* out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) return false;
    char buf[1024];
    out->clear();
    while (true) {
        size_t n = fread(buf, 1, sizeof(buf), f);
        if (n == 0) break;
        out->append(buf, n);
    }
    fclose(f);
    return true;
}

static std::string CachePathFor(const std::string& src_path) {
    uint32_t h = Crc32(src_path.data(), src_path.size());
    std::string name;
    for (char c : src_path) {
        if (c == '/') continue;
        name.push_back(c);
    }
    if (name.size() > 28) name = name.substr(name.size() - 28);
    char suffix[16];
    snprintf(suffix, sizeof(suffix), "_%08x.luac", (unsigned)h);
    return std::string(AGENT_DIR_CACHE) + "/" + name + suffix;
}

static bool SpaceFor(size_t need) {
    SpaceInfo si = Runtime::Get().Space(AGENT_DIR_RUNTIME);
    if (!si.mounted) return false;
    return si.free_bytes > need + s_reserve;
}

void Purge() {
    DIR* d = opendir(AGENT_DIR_CACHE);
    if (d == nullptr) return;
    struct dirent* e = nullptr;
    int removed = 0;
    while ((e = readdir(d)) != nullptr) {
        if (e->d_name[0] == '.') continue;
        std::string p = std::string(AGENT_DIR_CACHE) + "/" + e->d_name;
        if (unlink(p.c_str()) == 0) removed++;
    }
    closedir(d);
    ESP_LOGI(TAG, "purge %d cached chunks", removed);
}

int PushSource(lua_State* L, const char* chunkname, const char* src, size_t len, std::string* err) {
    int rc = luaL_loadbufferx(L, src, len, chunkname, "t");
    if (rc != LUA_OK && err != nullptr) {
        const char* msg = lua_tostring(L, -1);
        *err = msg ? msg : "compile failed";
        lua_pop(L, 1);
    }
    return rc;
}

struct DumpBuf {
    std::string data;
};

static int DumpWriter(lua_State* L, const void* p, size_t sz, void* ud) {
    (void)L;
    auto* buf = static_cast<DumpBuf*>(ud);
    buf->data.append(static_cast<const char*>(p), sz);
    return 0;
}

static bool LoadCached(lua_State* L, const std::string& cache_path, uint32_t src_crc, uint32_t src_len) {
    std::string raw;
    if (!ReadWholeFile(cache_path, &raw)) return false;
    if (raw.size() < sizeof(CacheHeader)) return false;
    CacheHeader hdr;
    memcpy(&hdr, raw.data(), sizeof(hdr));
    if (memcmp(hdr.magic, "XZC1", 4) != 0) return false;
    if (hdr.src_crc != src_crc || hdr.src_len != src_len) return false;
    if (raw.size() != sizeof(CacheHeader) + hdr.code_len) return false;
    const char* code = raw.data() + sizeof(CacheHeader);
    if (Crc32(code, hdr.code_len) != hdr.code_crc) return false;

    // "b" 强制二进制 chunk；不带 't' 检查，防止源里混了文本模式
    if (luaL_loadbufferx(L, code, hdr.code_len, "@cached", "b") != LUA_OK) {
        lua_pop(L, 1);
        return false;
    }
    return true;
}

static void StoreCached(const std::string& cache_path, const std::string& code, uint32_t src_crc,
                        uint32_t src_len) {
    if (!SpaceFor(code.size() + sizeof(CacheHeader))) {
        s_stats.skipped_no_space++;
        return;
    }
    CacheHeader hdr;
    memcpy(hdr.magic, "XZC1", 4);
    hdr.src_crc = src_crc;
    hdr.src_len = src_len;
    hdr.code_crc = Crc32(code.data(), code.size());
    hdr.code_len = static_cast<uint32_t>(code.size());

    FILE* f = fopen(cache_path.c_str(), "wb");
    if (f == nullptr) return;
    fwrite(&hdr, 1, sizeof(hdr), f);
    fwrite(code.data(), 1, code.size(), f);
    fclose(f);
    s_stats.stored++;
}

int PushChunk(lua_State* L, const std::string& path, std::string* err) {
    std::string src;
    if (!ReadWholeFile(path, &src)) {
        if (err) *err = "cannot read " + path;
        return LUA_ERRFILE;
    }
    uint32_t src_crc = Crc32(src.data(), src.size());
    bool cache_ok = s_enabled && Runtime::Get().Mounted(AGENT_DIR_RUNTIME);
    std::string cache_path = cache_ok ? CachePathFor(path) : std::string();

    if (cache_ok && LoadCached(L, cache_path, src_crc, static_cast<uint32_t>(src.size()))) {
        s_stats.hits++;
        return LUA_OK;
    }
    if (!cache_ok) s_stats.bypass++;

    std::string chunkname = "@" + path;
    int rc = luaL_loadbufferx(L, src.data(), src.size(), chunkname.c_str(), "t");
    if (rc != LUA_OK) {
        if (err != nullptr) {
            const char* msg = lua_tostring(L, -1);
            *err = msg ? msg : "compile failed";
            lua_pop(L, 1);
        }
        return rc;
    }
    s_stats.misses++;

    if (cache_ok) {
        DumpBuf buf;
        if (lua_dump(L, DumpWriter, &buf, 0) == 0 && !buf.data.empty()) {
            StoreCached(cache_path, buf.data, src_crc, static_cast<uint32_t>(src.size()));
        }
    }
    return LUA_OK;
}

}  // namespace cache
}  // namespace agent
