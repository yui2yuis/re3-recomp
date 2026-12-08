#!/bin/bash
# build_vita.sh - Parameterized PS Vita build template for pcrecomp Win32 static recompilation.
#
# Usage:
#   ./build_vita.sh                              # Release VPK (RECOMP_VITA_ENABLE_LOG=0)
#   RECOMP_VITA_ENABLE_LOG=1 ./build_vita.sh     # Profiling VPK ([perf] + 500Hz [hot] + ux0: log)
set -euo pipefail

export VITASDK="${VITASDK:-/usr/local/vitasdk}"
export PATH="$VITASDK/bin:$PATH"

# ---- Game Parameters (override via env or edit here) ----
GAME_TAG="${GAME_TAG:-game}"
GAME_TITLE="${GAME_TITLE:-Win32 Game}"
TITLE_ID="${TITLE_ID:-PCRE00001}"
GUEST_W="${GUEST_W:-640}"
GUEST_H="${GUEST_H:-480}"
SWAP_INTERVAL="${SWAP_INTERVAL:-2}" # 2 = 30 FPS VBlank cap, 1 = 60 FPS
ENABLE_LOG="${RECOMP_VITA_ENABLE_LOG:-0}"

HERE="$(cd "$(dirname "$0")/.." && pwd)"
PCRECOMP="${PCRECOMP:-$HERE/deps/pcrecomp}"
PLMPEG="${PLMPEG:-$HERE/deps/pl_mpeg}"
GEN="${GEN:-$HERE/gen/c}"
B="${BUILD_DIR:-$HERE/build/vita}"
OBJ="$B/obj"
SYS="$B/sce_sys"
OUT_VPK="${OUT_VPK:-$HERE/${GAME_TAG}_vita.vpk}"

CC="arm-vita-eabi-gcc"
JOBS="${JOBS:-$(nproc)}"
OPT_GEN="${OPT_GEN:--O2}"
OPT_RT="${OPT_RT:--O3 -ffast-math}"

HLE="$PCRECOMP/runtime/win32hle"
R32="$PCRECOMP/runtime/recomp32"

mkdir -p "$OBJ" "$SYS/livearea/contents"

SDL2_CFLAGS="$("$VITASDK/arm-vita-eabi/bin/sdl2-config" --cflags)"
SDL2_LIBS="$("$VITASDK/arm-vita-eabi/bin/sdl2-config" --libs)"

COMMON="-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -fno-strict-aliasing -fwrapv -fno-math-errno -w \
  $SDL2_CFLAGS \
  -I$VITASDK/arm-vita-eabi/include \
  -I$HERE/runtime \
  -I$R32 -I$HLE -I$GEN -I$PLMPEG \
  -DHLE_NO_METAL \
  -DRECOMP_VITA_ENABLE_LOG=$ENABLE_LOG \
  -DVITA_GAME_TAG=\"$GAME_TAG\" \
  -DVITA_GAME_TITLE=\"$GAME_TITLE\" \
  -DVITA_GUEST_W=$GUEST_W -DVITA_GUEST_H=$GUEST_H \
  -DVITA_SWAP_INTERVAL=$SWAP_INTERVAL \
  -DRECOMP_X87_RING -DRECOMP_LOCAL_REGS -DRECOMP_X87_LOCAL -DRECOMP_LOCAL_MEMBASE \
  -DRECOMP_RESOLVE_CACHE=4096 -DRECOMP_NO_ICALL_TRACE -DRECOMP_ICALL_SITE_CACHE"

# Invalidate runtime objects if log flag changed
FLAGS_STAMP="$B/.log_flag"
if [ ! -f "$FLAGS_STAMP" ] || [ "$(cat "$FLAGS_STAMP")" != "$ENABLE_LOG" ]; then
  rm -f "$OBJ"/rt_*.o
  printf '%s' "$ENABLE_LOG" > "$FLAGS_STAMP"
fi

# ---- Add game-specific -Wl,--wrap=sub_XXXXXXXX hotspot overrides here ----
WRAP_FLAGS=(
  -Wl,--wrap=__aeabi_uidiv
  -Wl,--wrap=__aeabi_idiv
  -Wl,--wrap=__aeabi_uidivmod
  -Wl,--wrap=__aeabi_idivmod
  # -Wl,--wrap=sub_00401000
)

compile() {
  local src="$1" obj="$2" extra="$3"
  if [ -f "$obj" ] && [ "$obj" -nt "$src" ]; then return 0; fi
  echo "  CC $(basename "$src")"
  $CC $COMMON $extra -c "$src" -o "$obj"
}
export -f compile
export CC COMMON

echo "[1/4] Compiling win32hle + Vita runtime ($OPT_RT, LOG=$ENABLE_LOG)..."
RT_SRCS=()
for f in "$HLE"/*.c; do
  case "$(basename "$f")" in *_selftest.c) continue ;; esac
  RT_SRCS+=("$f")
done
RT_SRCS+=(
  "$HERE/runtime/vita_fastops.c"
  "$HERE/runtime/vita_audio_acm.c"
  "$HERE/runtime/vita_movie_plm.c"
  "$HERE/runtime/d3d_vitagl.c"
  "$HERE/runtime/vita_input_pad_touch.c"
  "$HERE/runtime/vita_main_template.c"
)
# Add game-specific shims/wrappers if present
for f in "$HERE"/game/*.c; do
  [ -f "$f" ] && RT_SRCS+=("$f")
done

RT_OBJS=()
PIDS=()
for f in "${RT_SRCS[@]}"; do
  o="$OBJ/rt_$(basename "$f" .c).o"
  RT_OBJS+=("$o")
  compile "$f" "$o" "$OPT_RT -D_GNU_SOURCE" &
  PIDS+=("$!")
  if [ "${#PIDS[@]}" -ge "$JOBS" ]; then wait "${PIDS[0]}"; PIDS=("${PIDS[@]:1}"); fi
done
for p in "${PIDS[@]}"; do wait "$p"; done

echo "[2/4] Compiling lifted x86 C files ($OPT_GEN)..."
GEN_OBJS=()
PIDS=()
for f in "$GEN"/*.c; do
  [ -f "$f" ] || continue
  o="$OBJ/gen_$(basename "$f" .c).o"
  GEN_OBJS+=("$o")
  compile "$f" "$o" "$OPT_GEN -include recomp_funcs.h" &
  PIDS+=("$!")
  if [ "${#PIDS[@]}" -ge "$JOBS" ]; then wait "${PIDS[0]}"; PIDS=("${PIDS[@]:1}"); fi
done
for p in "${PIDS[@]}"; do wait "$p"; done

echo "[3/4] Linking ELF -> eboot.bin..."
# MANDATORY INVARIANT: Force-pull pthread symbols so libgcc __gthread_active_p() == 1
# and __thread TLS variables (g_ms, g_tls, etc.) are genuinely per-thread on VitaSDK!
link_elf() {
  local extra="${1:-}"
  arm-vita-eabi-g++ -Wl,-q $extra -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb \
    -o "$B/${GAME_TAG}.elf" "${GEN_OBJS[@]}" "${RT_OBJS[@]}" \
    -Wl,-u,pthread_cancel \
    -Wl,-u,pthread_key_create \
    -Wl,-u,pthread_getspecific \
    -Wl,-u,pthread_setspecific \
    -Wl,-u,pthread_once \
    -Wl,-u,pthread_mutex_init \
    -Wl,-u,pthread_mutex_lock \
    -Wl,-u,pthread_mutex_unlock \
    "${WRAP_FLAGS[@]}" \
    -lvitaGL -lvitashark -lSceShaccCgExt -ltaihen_stub -lSceShaccCg_stub \
    -lSceKernelDmacMgr_stub -lSceRtc_stub -lSceTouch_stub -lturbojpeg -lmathneon \
    $SDL2_LIBS -lpthread -lm
}

link_elf
# MANDATORY INVARIANT: Ensure >= 32 KB gap between LOAD seg0 and LOAD seg1 for vita-elf-create.
GAP_INFO="$(arm-vita-eabi-readelf -l "$B/${GAME_TAG}.elf" | awk '/LOAD/{print $3, $6}')"
SEG0_END="$(echo "$GAP_INFO" | awk 'NR==1{printf "%d", strtonum($1)+strtonum($2)}')"
SEG1_START="$(echo "$GAP_INFO" | awk 'NR==2{printf "%d", strtonum($1)}')"
if [ $((SEG1_START - SEG0_END)) -lt 32768 ]; then
  NEW_DATA="$(printf '0x%x' $(( ((SEG0_END + 65536 + 65535) / 65536) * 65536 )))"
  echo "  Adjusting .data start to $NEW_DATA for vita-elf-create..."
  link_elf "-Wl,-Tdata=$NEW_DATA"
fi

cp "$B/${GAME_TAG}.elf" "$B/${GAME_TAG}.unstripped.elf"
arm-vita-eabi-strip -g "$B/${GAME_TAG}.elf"
vita-elf-create "$B/${GAME_TAG}.elf" "$B/${GAME_TAG}.velf"
vita-make-fself -c -s -na "$B/${GAME_TAG}.velf" "$B/eboot.bin"

echo "[4/4] Packaging VPK (ATTRIBUTE2=12 high-mem mode)..."
# LiveArea assets MUST be 8-bit indexed PNGs (icon0 128x128, bg 840x500, startup 280x158).
for a in icon0.png livearea/contents/bg.png livearea/contents/startup.png livearea/contents/template.xml; do
  if [ ! -f "$SYS/$a" ]; then
    echo "ERROR: missing $SYS/$a (generate 8-bit indexed PNGs, see AGENT_PORTING_SPEC.md 1.2)" >&2
    exit 1
  fi
done
vita-mksfoex -s "TITLE_ID=$TITLE_ID" -d ATTRIBUTE2=12 "$GAME_TITLE" "$B/param.sfo"
vita-pack-vpk -s "$B/param.sfo" -b "$B/eboot.bin" \
  -a "$SYS/icon0.png=sce_sys/icon0.png" \
  -a "$SYS/livearea/contents/bg.png=sce_sys/livearea/contents/bg.png" \
  -a "$SYS/livearea/contents/startup.png=sce_sys/livearea/contents/startup.png" \
  -a "$SYS/livearea/contents/template.xml=sce_sys/livearea/contents/template.xml" \
  "$OUT_VPK"

echo "DONE: $OUT_VPK"
