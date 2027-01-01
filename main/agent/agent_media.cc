// agent_media.cc —— 声音与画面：Lua 直接能调，不用改固件就能换素材
//
// 设计原则：
//   - 声音走 AudioCodec（板子自己的 I2S/ES8311/...），不另起一套音频链路；
//   - 画面走 canvas（AgentUI 里那块 RGB565 缓冲），素材在 PC 侧转成裸图再推进来，
//     设备端只做一次 memcpy —— 解码放服务器/PC，别在 MCU 上啃 JPEG。
#include "agent_media.h"

#include "audio/audio_codec.h"
#include "board.h"

#include <cstdio>
#include <cstring>
#include <cmath>
#include <vector>

#include "board.h"
#include "display.h"
#include "agent_ui.h"

namespace agent {

static AudioCodec* Codec() {
    return Board::GetInstance().GetAudioCodec();
}

// 一次喂给 codec 的帧数；240 = 24kHz 下 10ms，够细也够省
static constexpr int kChunk = 240;

static void WriteSamples(const int16_t* data, int frames, int channels) {
    AudioCodec* codec = Codec();
    if (codec == nullptr) return;
    std::vector<int16_t> buf(data, data + frames * channels);
    // AudioCodec::Write 是 protected，对外只给 OutputData(vector)
    codec->OutputData(buf);
}

// audio.tone(freq, ms)
static int l_audio_tone(lua_State* L) {
    AudioCodec* codec = Codec();
    if (codec == nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "audio.tone: 这块板子没有 AudioCodec");
        return 2;
    }
    double freq = luaL_optnumber(L, 1, 440.0);
    int ms = static_cast<int>(luaL_optinteger(L, 2, 200));
    if (ms <= 0) ms = 100;

    int rate = codec->output_sample_rate();
    if (rate <= 0) rate = 16000;
    codec->EnableOutput(true);

    int total = rate * ms / 1000;
    std::vector<int16_t> chunk;
    chunk.reserve(kChunk);
    double phase = 0.0;
    double step = 2.0 * M_PI * freq / rate;
    for (int done = 0; done < total; done += kChunk) {
        int n = (total - done > kChunk) ? kChunk : (total - done);
        chunk.clear();
        for (int i = 0; i < n; i++) {
            double v = std::sin(phase) * 12000.0;
            chunk.push_back(static_cast<int16_t>(v));
            phase += step;
            if (phase > 2 * M_PI) phase -= 2 * M_PI;
        }
        WriteSamples(chunk.data(), n, 1);
    }
    lua_pushinteger(L, total);
    return 1;
}

namespace {

struct WavHeader {
    int channels = 1;
    int rate = 16000;
    int bits = 16;
    long data_offset = 0;
    long data_size = 0;
};

bool ReadWavHeader(FILE* f, WavHeader* out) {
    char riff[12];
    if (fread(riff, 1, 12, f) != 12) return false;
    if (memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0) return false;

    bool got_fmt = false;
    char chunk[8];
    while (fread(chunk, 1, 8, f) == 8) {
        uint32_t size = static_cast<uint8_t>(chunk[4]) |
                        (static_cast<uint8_t>(chunk[5]) << 8) |
                        (static_cast<uint8_t>(chunk[6]) << 16) |
                        (static_cast<uint32_t>(static_cast<uint8_t>(chunk[7])) << 24);
        if (memcmp(chunk, "fmt ", 4) == 0) {
            unsigned char fmt[16];
            if (fread(fmt, 1, 16, f) != 16) return false;
            out->channels = fmt[2] | (fmt[3] << 8);
            out->rate = fmt[4] | (fmt[5] << 8) | (fmt[6] << 16) | (fmt[7] << 24);
            out->bits = fmt[14] | (fmt[15] << 8);
            got_fmt = true;
            if (size > 16) fseek(f, size - 16, SEEK_CUR);
        } else if (memcmp(chunk, "data", 4) == 0) {
            out->data_offset = ftell(f);
            out->data_size = size;
            return got_fmt;
        } else {
            fseek(f, static_cast<long>(size), SEEK_CUR);
        }
    }
    return false;
}

}  // namespace

// audio.play(path)
static int l_audio_play(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    AudioCodec* codec = Codec();
    if (codec == nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "audio.play: 这块板子没有 AudioCodec");
        return 2;
    }
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        lua_pushnil(L);
        lua_pushfstring(L, "audio.play: 打不开 %s", path);
        return 2;
    }
    WavHeader header;
    if (!ReadWavHeader(f, &header) || header.bits != 16) {
        fclose(f);
        lua_pushnil(L);
        lua_pushstring(L, "audio.play: 只吃 16-bit PCM WAV");
        return 2;
    }

    int dst_rate = codec->output_sample_rate();
    if (dst_rate <= 0) dst_rate = 16000;
    codec->EnableOutput(true);

    int src_ch = header.channels > 0 ? header.channels : 1;
    double step = static_cast<double>(header.rate) / dst_rate;
    const int src_frames = kChunk * 3;  // 一次多读一点，重采样要余量
    std::vector<int16_t> raw(src_frames * src_ch);
    std::vector<int16_t> out(kChunk);
    double pos = 0.0;
    long remaining = header.data_size;
    long produced = 0;

    while (remaining > 0) {
        size_t want = static_cast<size_t>(src_frames);
        size_t got = fread(raw.data(), sizeof(int16_t), want * src_ch, f);
        if (got == 0) break;
        int frames_read = static_cast<int>(got / src_ch);
        remaining -= static_cast<long>(got * sizeof(int16_t));
        if (frames_read <= 0) break;

        int n = 0;
        while (pos < frames_read - 1 && n < kChunk) {
            int i0 = static_cast<int>(pos);
            int i1 = i0 + 1;
            double frac = pos - i0;
            int32_t acc = 0;
            for (int c = 0; c < src_ch; c++) {
                int32_t s0 = raw[static_cast<size_t>(i0) * src_ch + c];
                int32_t s1 = raw[static_cast<size_t>(i1) * src_ch + c];
                acc += static_cast<int32_t>(s0 + (s1 - s0) * frac);
            }
            out[n++] = static_cast<int16_t>(acc / src_ch);
            pos += step;
        }
        if (n > 0) {
            WriteSamples(out.data(), n, 1);
            produced += n;
        }
        // 把没消费完的尾巴挪到缓冲区前头，接上下一批
        int used = static_cast<int>(pos);
        if (used > 0 && used < frames_read) {
            int keep = frames_read - used;
            memmove(raw.data(), raw.data() + static_cast<size_t>(used) * src_ch,
                    static_cast<size_t>(keep) * src_ch * sizeof(int16_t));
            size_t more = fread(raw.data() + static_cast<size_t>(keep) * src_ch, sizeof(int16_t),
                                static_cast<size_t>(src_frames - keep) * src_ch, f);
            remaining -= static_cast<long>(more * sizeof(int16_t));
            frames_read = keep + static_cast<int>(more / src_ch);
        }
        pos -= used;
    }
    fclose(f);
    lua_pushinteger(L, produced);
    return 1;
}

// audio.volume([0..100])
static int l_audio_volume(lua_State* L) {
    AudioCodec* codec = Codec();
    if (codec == nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "audio.volume: 这块板子没有 AudioCodec");
        return 2;
    }
    if (lua_gettop(L) >= 1 && lua_isnumber(L, 1)) {
        int v = static_cast<int>(lua_tointeger(L, 1));
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        codec->SetOutputVolume(v);
    }
    lua_pushinteger(L, codec->output_volume());
    return 1;
}

// audio.info()
static int l_audio_info(lua_State* L) {
    AudioCodec* codec = Codec();
    if (codec == nullptr) {
        lua_pushnil(L);
        lua_pushstring(L, "audio.info: 这块板子没有 AudioCodec");
        return 2;
    }
    lua_newtable(L);
    lua_pushinteger(L, codec->output_sample_rate());
    lua_setfield(L, -2, "rate");
    lua_pushinteger(L, codec->output_channels());
    lua_setfield(L, -2, "channels");
    lua_pushinteger(L, codec->output_volume());
    lua_setfield(L, -2, "volume");
    lua_pushboolean(L, codec->output_enabled());
    lua_setfield(L, -2, "enabled");
    return 1;
}

// ui.blit(path[, w, h]) —— RGB565 裸图，自带 8 字节头 "XZIM" + w/h 也认
static int l_ui_blit(lua_State* L) {
    const char* path = luaL_checkstring(L, 1);
    FILE* f = fopen(path, "rb");
    if (f == nullptr) {
        lua_pushnil(L);
        lua_pushfstring(L, "ui.blit: 打不开 %s", path);
        return 2;
    }
    unsigned char head[8];
    size_t n = fread(head, 1, 8, f);
    int w = static_cast<int>(luaL_optinteger(L, 2, 0));
    int h = static_cast<int>(luaL_optinteger(L, 3, 0));
    long offset = 0;
    if (n == 8 && memcmp(head, "XZIM", 4) == 0) {
        w = head[4] | (head[5] << 8);
        h = head[6] | (head[7] << 8);
        offset = 8;
    } else {
        offset = 0;
    }
    if (w <= 0 || h <= 0) {
        fclose(f);
        lua_pushnil(L);
        lua_pushstring(L, "ui.blit: 需要宽高（裸图不带 XZIM 头时）");
        return 2;
    }
    size_t bytes = static_cast<size_t>(w) * h * 2;
    std::vector<uint8_t> buf(bytes);
    fseek(f, offset, SEEK_SET);
    size_t got = fread(buf.data(), 1, bytes, f);
    fclose(f);
    if (got != bytes) {
        lua_pushnil(L);
        lua_pushfstring(L, "ui.blit: 数据不足（要 %u 字节，实得 %u）",
                        (unsigned)bytes, (unsigned)got);
        return 2;
    }
    if (!AgentUI::GetInstance().BlitRgb565(buf.data(), w, h)) {
        lua_pushnil(L);
        lua_pushstring(L, "ui.blit: canvas 没开或尺寸对不上，先 ui.begin(w, h)");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static const luaL_Reg kAudio[] = {
    {"tone", l_audio_tone},
    {"play", l_audio_play},
    {"volume", l_audio_volume},
    {"info", l_audio_info},
    {nullptr, nullptr},
};

void RegisterMediaBindings(lua_State* L) {
    lua_getglobal(L, "audio");
    if (!lua_istable(L, -1)) {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setglobal(L, "audio");
    }
    for (const luaL_Reg* r = kAudio; r->name != nullptr; r++) {
        lua_pushcfunction(L, r->func);
        lua_setfield(L, -2, r->name);
    }
    lua_pop(L, 1);

    // ui.blit 挂到已有的 ui 表上（v1 的 status/notify/canvas 都还在）
    lua_getglobal(L, "ui");
    if (lua_istable(L, -1)) {
        lua_pushcfunction(L, l_ui_blit);
        lua_setfield(L, -2, "blit");
    }
    lua_pop(L, 1);
}

}  // namespace agent
