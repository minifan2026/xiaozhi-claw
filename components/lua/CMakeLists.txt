# Lua 5.4.7 embedded runtime for xiaozhi-agent
# ------------------------------------------------
# 只编译核心 + 标准库，不含 lua.c / luac.c（独立解释器与编译器）。
# 目标设备无 POSIX 环境：不定义 LUA_USE_POSIX / LUA_USE_LINUX，
# 因此 popen、dlopen、mkstemp 等不可用的调用在编译期即被排除；
# 文件与网络能力改由 agent 层的 C 绑定提供（见 main/agent/agent_lua_api.cc）。

set(LUA_SOURCES
    "src/lapi.c"
    "src/lauxlib.c"
    "src/lbaselib.c"
    "src/lcode.c"
    "src/lcorolib.c"
    "src/lctype.c"
    "src/ldblib.c"
    "src/ldebug.c"
    "src/ldo.c"
    "src/ldump.c"
    "src/lfunc.c"
    "src/lgc.c"
    "src/linit.c"
    "src/liolib.c"
    "src/llex.c"
    "src/lmathlib.c"
    "src/lmem.c"
    "src/loadlib.c"
    "src/lobject.c"
    "src/lopcodes.c"
    "src/loslib.c"
    "src/lparser.c"
    "src/lstate.c"
    "src/lstring.c"
    "src/lstrlib.c"
    "src/ltable.c"
    "src/ltablib.c"
    "src/ltm.c"
    "src/lundump.c"
    "src/lutf8lib.c"
    "src/lvm.c"
    "src/lzio.c"
)

idf_component_register(
    SRCS ${LUA_SOURCES}
    INCLUDE_DIRS "src"
)

# 嵌入式裁剪：去掉用不到的重型特性，保留完整语义。
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    LUA_COMPAT_5_3=1
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wno-unused-parameter
    -Wno-sign-compare
    -Wno-missing-field-initializers
    -Wno-old-style-definition
    -Wno-implicit-fallthrough
)
