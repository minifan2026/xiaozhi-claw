// agent_media.h —— Lua 侧的多媒体口子
//
// 两个表：
//   audio.tone(freq, ms)      生成一段正弦测试音（不需要任何素材文件）
//   audio.play(path)          播 16-bit PCM WAV（自动重采样到 codec 输出率）
//   audio.volume([0..100])    读/设音量
//   audio.info()              { rate, channels, volume, enabled }
//   ui.blit(path[, w, h])     把 RGB565 裸图直接贴进 canvas（PC 侧转好再推过来）
#pragma once

#include "agent_engine.h"

namespace agent {

void RegisterMediaBindings(lua_State* L);

}  // namespace agent
