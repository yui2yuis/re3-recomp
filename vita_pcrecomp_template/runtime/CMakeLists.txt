# CMakeLists.txt - Parameterized VitaSDK CMake template for pcrecomp Win32 -> PS Vita ports.
#
# Configure:
#   cmake -B build/vita -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake \
#         -DGAME_TAG=tempest -DGAME_TITLE="The Tempest" -DTITLE_ID=TMPT00001 \
#         -DRECOMP_VITA_ENABLE_LOG=0
# Build:
#   cmake --build build/vita -j$(nproc)
cmake_minimum_required(VERSION 3.16)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "VitaSDK toolchain")
  else()
    message(FATAL_ERROR "Set VITASDK or pass -DCMAKE_TOOLCHAIN_FILE=$VITASDK/share/vita.toolchain.cmake")
  endif()
endif()

project(vita_pcrecomp_port C CXX)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

# ---- Game Parameters ----
set(GAME_TAG               "game"        CACHE STRING "Short lowercase tag & ux0:data/<tag> dir")
set(GAME_TITLE             "Win32 Game"  CACHE STRING "LiveArea display title")
set(TITLE_ID               "PCRE00001"   CACHE STRING "9-char PS Vita Title ID")
set(GUEST_W                640           CACHE STRING "Guest logical width")
set(GUEST_H                480           CACHE STRING "Guest logical height")
set(SWAP_INTERVAL          2             CACHE STRING "VBlank interval (2=30fps, 1=60fps)")
set(RECOMP_VITA_ENABLE_LOG 0             CACHE STRING "0=release (no ux0 log), 1=profiling log")

set(PCRECOMP_DIR "${CMAKE_SOURCE_DIR}/deps/pcrecomp" CACHE PATH "Path to pcrecomp checkout")
set(PLMPEG_DIR   "${CMAKE_SOURCE_DIR}/deps/pl_mpeg"  CACHE PATH "Path to pl_mpeg checkout")
set(GEN_DIR      "${CMAKE_SOURCE_DIR}/gen/c"         CACHE PATH "Path to lifted x86 C directory")

# ---- Architecture & pcrecomp ARMv7 flags ----
set(VITA_ARCH_FLAGS "-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -fno-strict-aliasing -fwrapv -fno-math-errno -w")
set(CMAKE_C_FLAGS   "${CMAKE_C_FLAGS} ${VITA_ARCH_FLAGS}")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${VITA_ARCH_FLAGS}")

set(COMMON_DEFS
  HLE_NO_METAL
  RECOMP_VITA_ENABLE_LOG=${RECOMP_VITA_ENABLE_LOG}
  VITA_GAME_TAG="${GAME_TAG}"
  VITA_GAME_TITLE="${GAME_TITLE}"
  VITA_GUEST_W=${GUEST_W}
  VITA_GUEST_H=${GUEST_H}
  VITA_SWAP_INTERVAL=${SWAP_INTERVAL}
  RECOMP_X87_RING
  RECOMP_LOCAL_REGS
  RECOMP_X87_LOCAL
  RECOMP_LOCAL_MEMBASE
  RECOMP_RESOLVE_CACHE=4096
  RECOMP_NO_ICALL_TRACE
  RECOMP_ICALL_SITE_CACHE
)

# ---- 1. Runtime library (-O3 -ffast-math) ----
file(GLOB HLE_SRCS "${PCRECOMP_DIR}/runtime/win32hle/*.c")
list(FILTER HLE_SRCS EXCLUDE REGEX ".*_selftest\\.c$")

file(GLOB GAME_SHIM_SRCS "${CMAKE_SOURCE_DIR}/game/*.c")

add_library(vita_runtime STATIC
  ${HLE_SRCS}
  ${CMAKE_CURRENT_LIST_DIR}/vita_fastops.c
  ${CMAKE_CURRENT_LIST_DIR}/vita_audio_acm.c
  ${CMAKE_CURRENT_LIST_DIR}/vita_movie_plm.c
  ${CMAKE_CURRENT_LIST_DIR}/d3d_vitagl.c
  ${CMAKE_CURRENT_LIST_DIR}/vita_input_pad_touch.c
  ${CMAKE_CURRENT_LIST_DIR}/vita_main_template.c
  ${GAME_SHIM_SRCS}
)
target_compile_options(vita_runtime PRIVATE -O3 -ffast-math -D_GNU_SOURCE)
target_compile_definitions(vita_runtime PRIVATE ${COMMON_DEFS})
target_include_directories(vita_runtime PUBLIC
  ${CMAKE_CURRENT_LIST_DIR}
  ${PCRECOMP_DIR}/runtime/recomp32
  ${PCRECOMP_DIR}/runtime/win32hle
  ${GEN_DIR}
  ${PLMPEG_DIR}
  "$ENV{VITASDK}/arm-vita-eabi/include/SDL2"
)

# ---- 2. Lifted x86 C objects (-O2 to avoid pathological compile times/code bloat) ----
file(GLOB GEN_SRCS "${GEN_DIR}/*.c")
add_library(lifted_guest STATIC ${GEN_SRCS})
target_compile_options(lifted_guest PRIVATE -O2 -include recomp_funcs.h)
target_compile_definitions(lifted_guest PRIVATE ${COMMON_DEFS})
target_include_directories(lifted_guest PRIVATE
  ${PCRECOMP_DIR}/runtime/recomp32
  ${PCRECOMP_DIR}/runtime/win32hle
  ${GEN_DIR}
)

# ---- 3. Final ELF + Mandatory VitaSDK Linker Invariants ----
add_executable(${GAME_TAG}.elf $<TARGET_OBJECTS:lifted_guest>)
target_link_libraries(${GAME_TAG}.elf
  vita_runtime
  lifted_guest
  vitaGL vitashark SceShaccCgExt taihen_stub SceShaccCg_stub
  SceKernelDmacMgr_stub SceRtc_stub SceTouch_stub turbojpeg mathneon
  SDL2 pthread m
)

# Force-link pthread TLS hooks (__gthread_active_p() == 1) + VFP fastdiv wraps
target_link_options(${GAME_TAG}.elf PRIVATE
  -Wl,-q
  -Wl,-u,pthread_cancel
  -Wl,-u,pthread_key_create
  -Wl,-u,pthread_getspecific
  -Wl,-u,pthread_setspecific
  -Wl,-u,pthread_once
  -Wl,-u,pthread_mutex_init
  -Wl,-u,pthread_mutex_lock
  -Wl,-u,pthread_mutex_unlock
  -Wl,--wrap=__aeabi_uidiv
  -Wl,--wrap=__aeabi_idiv
  -Wl,--wrap=__aeabi_uidivmod
  -Wl,--wrap=__aeabi_idivmod
  # Append game-specific -Wl,--wrap=sub_XXXXXXXX hotspot overrides here:
)

# ---- 4. eboot.bin & VPK (ATTRIBUTE2=12 extended memory mode) ----
set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")
set(VITA_MAKE_FSELF_FLAGS "${VITA_MAKE_FSELF_FLAGS} -c -s -na")

vita_create_self(eboot.bin ${GAME_TAG}.elf)
vita_create_vpk(${GAME_TAG}_vita.vpk ${TITLE_ID} eboot.bin
  VERSION 01.00
  NAME "${GAME_TITLE}"
  FILE sce_sys/icon0.png sce_sys/icon0.png
  FILE sce_sys/livearea/contents/bg.png sce_sys/livearea/contents/bg.png
  FILE sce_sys/livearea/contents/startup.png sce_sys/livearea/contents/startup.png
  FILE sce_sys/livearea/contents/template.xml sce_sys/livearea/contents/template.xml
)
