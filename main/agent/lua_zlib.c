// lua_zlib.c —— Lua 侧的 zlib 绑定（zlib.compress / uncompress / crc32 / adler32）
//
// 设备上需要压缩的场景：把日志/JSON 压小再走 MCP、解 HTTP 的 gzip 内容、
// 校验固件/资源包的 CRC。底层直接用 zlib（IDF 组件 espressif/zlib）。
//
//   zlib.compress(data[, level])  -> deflated 字符串（zlib 头 + adler32，标准格式）
//   zlib.uncompress(data)         -> 解压后的字符串
//   zlib.deflate(data[, level])   -> 裸 deflate
//   zlib.inflate(data)            -> 解裸 deflate
//   zlib.crc32(data[, init])      -> 整数
//   zlib.adler32(data[, init])    -> 整数
#include <zlib.h>
#include <string.h>
#include <stdlib.h>

#include "lua.h"
#include "lauxlib.h"

#define ZLIB_MAX_OUT (2 * 1024 * 1024)   // 单次解压上限，防爆内存

static void push_error(lua_State* L, const char* what, int code) {
    lua_pushnil(L);
    lua_pushfstring(L, "%s: zlib error %d", what, code);
}

static int l_compress(lua_State* L) {
    size_t len = 0;
    const char* data = luaL_checklstring(L, 1, &len);
    int level = (int)luaL_optinteger(L, 2, Z_DEFAULT_COMPRESSION);
    uLongf out_len = compressBound((uLong)len);
    if (out_len == 0 || out_len > ZLIB_MAX_OUT) {
        return luaL_error(L, "compress: input too large (%u bytes)", (unsigned)len);
    }
    char* out = (char*)malloc(out_len);
    if (out == nullptr) return luaL_error(L, "compress: out of memory");
    int rc = compress2((Bytef*)out, &out_len, (const Bytef*)data, (uLong)len, level);
    if (rc != Z_OK) {
        free(out);
        push_error(L, "compress", rc);
        return 2;
    }
    lua_pushlstring(L, out, (size_t)out_len);
    free(out);
    return 1;
}

// 解压：不知道原始大小，按 2 倍起步翻倍扩容
static int l_uncompress_common(lua_State* L, int raw) {
    size_t len = 0;
    const char* data = luaL_checklstring(L, 1, &len);
    size_t cap = len * 4 + 256;
    if (cap > ZLIB_MAX_OUT) cap = ZLIB_MAX_OUT;
    char* out = (char*)malloc(cap);
    if (out == nullptr) return luaL_error(L, "uncompress: out of memory");

    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    int rc = raw ? inflateInit2(&zs, -MAX_WBITS) : inflateInit(&zs);
    if (rc != Z_OK) {
        free(out);
        push_error(L, "uncompress", rc);
        return 2;
    }
    zs.next_in = (Bytef*)data;
    zs.avail_in = (uInt)len;
    size_t total = 0;
    while (true) {
        zs.next_out = (Bytef*)(out + total);
        zs.avail_out = (uInt)(cap - total);
        rc = inflate(&zs, Z_NO_FLUSH);
        total = cap - zs.avail_out;
        if (rc == Z_STREAM_END) break;
        if (rc != Z_OK && rc != Z_BUF_ERROR) {
            inflateEnd(&zs);
            free(out);
            push_error(L, "uncompress", rc);
            return 2;
        }
        if (zs.avail_out == 0) {
            if (cap >= ZLIB_MAX_OUT) {
                inflateEnd(&zs);
                free(out);
                lua_pushnil(L);
                lua_pushstring(L, "uncompress: output larger than 2MB");
                return 2;
            }
            size_t next = cap * 2;
            if (next > ZLIB_MAX_OUT) next = ZLIB_MAX_OUT;
            char* bigger = (char*)realloc(out, next);
            if (bigger == nullptr) {
                inflateEnd(&zs);
                free(out);
                return luaL_error(L, "uncompress: out of memory");
            }
            out = bigger;
            cap = next;
        }
    }
    inflateEnd(&zs);
    lua_pushlstring(L, out, total);
    free(out);
    return 1;
}

static int l_uncompress(lua_State* L) { return l_uncompress_common(L, 0); }
static int l_inflate(lua_State* L) { return l_uncompress_common(L, 1); }

static int l_deflate(lua_State* L) {
    size_t len = 0;
    const char* data = luaL_checklstring(L, 1, &len);
    int level = (int)luaL_optinteger(L, 2, Z_DEFAULT_COMPRESSION);
    z_stream zs;
    memset(&zs, 0, sizeof(zs));
    if (deflateInit2(&zs, level, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
        lua_pushnil(L);
        lua_pushstring(L, "deflate: init failed");
        return 2;
    }
    uLong bound = deflateBound(&zs, (uLong)len);
    char* out = (char*)malloc(bound);
    if (out == nullptr) {
        deflateEnd(&zs);
        return luaL_error(L, "deflate: out of memory");
    }
    zs.next_in = (Bytef*)data;
    zs.avail_in = (uInt)len;
    zs.next_out = (Bytef*)out;
    zs.avail_out = (uInt)bound;
    int rc = deflate(&zs, Z_FINISH);
    size_t produced = bound - zs.avail_out;
    deflateEnd(&zs);
    if (rc != Z_STREAM_END) {
        free(out);
        lua_pushnil(L);
        lua_pushfstring(L, "deflate: zlib error %d", rc);
        return 2;
    }
    lua_pushlstring(L, out, produced);
    free(out);
    return 1;
}

static int l_crc32(lua_State* L) {
    size_t len = 0;
    const char* data = luaL_checklstring(L, 1, &len);
    uLong init = (uLong)luaL_optinteger(L, 2, 0);
    lua_pushinteger(L, (lua_Integer)crc32(init, (const Bytef*)data, (uInt)len));
    return 1;
}

static int l_adler32(lua_State* L) {
    size_t len = 0;
    const char* data = luaL_checklstring(L, 1, &len);
    uLong init = (uLong)luaL_optinteger(L, 2, 1);
    lua_pushinteger(L, (lua_Integer)adler32(init, (const Bytef*)data, (uInt)len));
    return 1;
}

int luaopen_zlib(lua_State* L) {
    static const luaL_Reg funcs[] = {
        {"compress", l_compress},
        {"uncompress", l_uncompress},
        {"deflate", l_deflate},
        {"inflate", l_inflate},
        {"crc32", l_crc32},
        {"adler32", l_adler32},
        {nullptr, nullptr},
    };
    luaL_newlib(L, funcs);
    lua_pushstring(L, "zlib (Lua binding over zlib)");
    lua_setfield(L, -2, "_VERSION");
    return 1;
}
