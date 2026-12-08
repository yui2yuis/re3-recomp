#!/bin/bash
# Build Resident Evil 3 (statically recompiled) for PlayStation Vita (.vpk)
# Gameplay-only host + native PS Vita controller.
set -euo pipefail

export VITASDK="${VITASDK:-/usr/local/vitasdk}"
export PATH="$VITASDK/bin:$PATH"

HERE="$(cd "$(dirname "$0")/.." && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
PCRECOMP="${PCRECOMP:-$ROOT/deps/pcrecomp}"
PLMPEG="${PLMPEG:-$ROOT/deps/pl_mpeg}"
GAME_DIR="${GAME_DIR:-$ROOT/re3}"

CC="arm-vita-eabi-gcc"
JOBS="${JOBS:-$(nproc)}"
OPT_GEN="${OPT_GEN:--O2}"
OPT_RT="${OPT_RT:--O3 -ffast-math}"
ENABLE_LOG="${RE3_VITA_ENABLE_LOG:-0}"

HLE="$PCRECOMP/runtime/win32hle"
R32="$PCRECOMP/runtime/recomp32"
GEN="$HERE/gen/c"
B="$HERE/build/vita"
OBJ="$B/obj"
SYS="$B/sce_sys"
OUT_VPK="$ROOT/re3_vita.vpk"

mkdir -p "$OBJ" "$SYS/livearea/contents"

SDL2_CFLAGS="$("$VITASDK/arm-vita-eabi/bin/sdl2-config" --cflags)"
SDL2_LIBS="$("$VITASDK/arm-vita-eabi/bin/sdl2-config" --libs)"

COMMON="-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -fno-strict-aliasing -fwrapv -fno-math-errno -w \
  $SDL2_CFLAGS \
  -I$VITASDK/arm-vita-eabi/include \
  -I$HERE/runtime/compat \
  -I$R32 -I$HLE -I$GEN -I$PLMPEG \
  -DHLE_NO_METAL \
  -DRE3_VITA_ENABLE_LOG=$ENABLE_LOG \
  -DRECOMP_X87_RING -DRECOMP_LOCAL_REGS -DRECOMP_X87_LOCAL -DRECOMP_LOCAL_MEMBASE \
  -DRECOMP_RESOLVE_CACHE=4096 -DRECOMP_NO_ICALL_TRACE -DRECOMP_ICALL_SITE_CACHE"

# Invalidate cached runtime objects when RE3_VITA_ENABLE_LOG changes
FLAGS_STAMP="$B/.log_flag"
if [ ! -f "$FLAGS_STAMP" ] || [ "$(cat "$FLAGS_STAMP")" != "$ENABLE_LOG" ]; then
  rm -f "$OBJ"/rt_*.o
  printf '%s' "$ENABLE_LOG" > "$FLAGS_STAMP"
fi

NEWEST_H="$(ls -t "$HLE"/*.h "$R32"/*.h 2>/dev/null | head -1 || true)"

compile() {
  local src="$1"
  local obj="$2"
  local extra="$3"
  local kind="${4:-}"
  if [ -f "$obj" ] && [ "$obj" -nt "$src" ]; then
    if [ "$kind" != "rt" ] || [ -z "$NEWEST_H" ] || [ "$obj" -nt "$NEWEST_H" ]; then
      return 0
    fi
  fi
  echo "  CC $(basename "$src")"
  $CC $COMMON $extra -c "$src" -o "$obj"
}
export -f compile
export CC COMMON NEWEST_H

echo "[1/4] Compiling win32hle and Vita host runtime..."
RT_SRCS=()
for f in "$HLE"/*.c; do
  case "$(basename "$f")" in
    *_selftest.c) continue ;;
  esac
  RT_SRCS+=("$f")
done
RT_SRCS+=(
  "$HERE/runtime/host/re3_shims.c"
  "$HERE/runtime/host/re3_movie.c"
  "$HERE/vita/vita_fastops.c"
  "$HERE/vita/vita_fastgte.c"
  "$HERE/vita/vita_present.c"
  "$HERE/vita/re3_vita_main.c"
  "$HERE/vita/re3_vita_pad.c"
)

RT_OBJS=()
PIDS=()
for f in "${RT_SRCS[@]}"; do
  o="$OBJ/rt_$(basename "$f" .c).o"
  RT_OBJS+=("$o")
  compile "$f" "$o" "$OPT_RT -D_GNU_SOURCE" rt &
  PIDS+=("$!")
  if [ "${#PIDS[@]}" -ge "$JOBS" ]; then
    wait "${PIDS[0]}"
    PIDS=("${PIDS[@]:1}")
  fi
done
for p in "${PIDS[@]}"; do wait "$p"; done

echo "[2/4] Compiling lifted Bio3_PC.exe C files ($OPT_GEN)..."
GEN_OBJS=()
PIDS=()
for f in "$GEN"/*.c; do
  o="$OBJ/gen_$(basename "$f" .c).o"
  GEN_OBJS+=("$o")
  compile "$f" "$o" "$OPT_GEN -include recomp_funcs.h" gen &
  PIDS+=("$!")
  if [ "${#PIDS[@]}" -ge "$JOBS" ]; then
    wait "${PIDS[0]}"
    PIDS=("${PIDS[@]:1}")
  fi
done
for p in "${PIDS[@]}"; do wait "$p"; done

echo "[3/4] Linking re3.elf -> eboot.bin..."
# Force-pull libpthread's TLS/emutls hooks so GCC libgcc __gthread_active_p()
# returns 1 and __thread variables (g_ms, g_tls, g_scr_*, etc.) are truly
# per-thread instead of falling back to single globals!
link_elf() {
  local extra="${1:-}"
  arm-vita-eabi-g++ -Wl,-q $extra -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb \
    -o "$B/re3.elf" "${GEN_OBJS[@]}" "${RT_OBJS[@]}" \
    -Wl,-u,pthread_cancel \
    -Wl,-u,pthread_key_create \
    -Wl,-u,pthread_getspecific \
    -Wl,-u,pthread_setspecific \
    -Wl,-u,pthread_once \
    -Wl,-u,pthread_mutex_init \
    -Wl,-u,pthread_mutex_lock \
    -Wl,-u,pthread_mutex_unlock \
    -Wl,--wrap=__aeabi_uidiv \
    -Wl,--wrap=__aeabi_idiv \
    -Wl,--wrap=__aeabi_uidivmod \
    -Wl,--wrap=__aeabi_idivmod \
    -Wl,--wrap=sub_004F0520 \
    -Wl,--wrap=sub_004F0550 \
    -Wl,--wrap=sub_004EFBDC \
    -Wl,--wrap=sub_004EFFC5 \
    -Wl,--wrap=sub_00419050 \
    -Wl,--wrap=sub_00419E90 \
    -Wl,--wrap=sub_0041AB50 \
    -Wl,--wrap=sub_0041B140 \
    -Wl,--wrap=sub_0041BB50 \
    -Wl,--wrap=sub_00418A30 \
    -Wl,--wrap=sub_0041C5C0 \
    -Wl,--wrap=sub_00507970 \
    -Wl,--wrap=sub_00507990 \
    -Wl,--wrap=sub_00507A20 \
    -Wl,--wrap=sub_00507BD0 \
    -Wl,--wrap=sub_00507DF0 \
    -Wl,--wrap=sub_00507E00 \
    -Wl,--wrap=sub_00415C40 \
    -Wl,--wrap=sub_00415A20 \
    -Wl,--wrap=sub_0041BBA0 \
    -Wl,--wrap=sub_00419470 \
    -Wl,--wrap=sub_00412010 \
    -Wl,--wrap=sub_00412940 \
    -Wl,--wrap=sub_00412D50 \
    -Wl,--wrap=sub_00412DC0 \
    -Wl,--wrap=sub_00422A10 \
    -Wl,--wrap=sub_004232A0 \
    -Wl,--wrap=sub_00423420 \
    -Wl,--wrap=sub_00431800 \
    -Wl,--wrap=sub_00431F60 \
    -Wl,--wrap=sub_004320F0 \
    -Wl,--wrap=sub_00434940 \
    -Wl,--wrap=sub_004203D0 \
    -Wl,--wrap=sub_0040A5D0 \
    -Wl,--wrap=sub_0040B1A0 \
    -Wl,--wrap=sub_0040B3E0 \
    -Wl,--wrap=sub_0040B6F0 \
    -Wl,--wrap=sub_0040B710 \
    -Wl,--wrap=sub_0040C040 \
    -Wl,--wrap=sub_0040C410 \
    -Wl,--wrap=sub_0040C760 \
    -Wl,--wrap=sub_0040CB70 \
    -Wl,--wrap=sub_0040D1D0 \
    -Wl,--wrap=sub_0040E0E0 \
    -Wl,--wrap=sub_0040E4B0 \
    -Wl,--wrap=sub_0040E7C0 \
    -Wl,--wrap=sub_0041F6A0 \
    -Wl,--wrap=sub_00422310 \
    -Wl,--wrap=sub_004227C0 \
    -Wl,--wrap=sub_004FA700 \
    -Wl,--wrap=sub_004FAD80 \
    -Wl,--wrap=sub_004FF420 \
    -Wl,--wrap=sub_004FF930 \
    -Wl,--wrap=sub_00500A00 \
    -Wl,--wrap=sub_00500C90 \
    -Wl,--wrap=sub_00502800 \
    -Wl,--wrap=sub_00502900 \
    -Wl,--wrap=sub_00502C00 \
    -Wl,--wrap=sub_005064D0 \
    -Wl,--wrap=sub_00502FE0 \
    -lvitaGL -lvitashark -lSceShaccCgExt -ltaihen_stub -lSceShaccCg_stub \
    -lSceKernelDmacMgr_stub -lSceRtc_stub -lturbojpeg -lmathneon \
    $SDL2_LIBS -lpthread -lm
}

link_elf
# Ensure at least 32 KB gap between LOAD seg0 and LOAD seg1 so vita-elf-create
# always has room to append SCE metadata at the end of segment 0.
GAP_INFO="$(arm-vita-eabi-readelf -l "$B/re3.elf" | awk '/LOAD/{print $3, $6}')"
SEG0_END="$(echo "$GAP_INFO" | awk 'NR==1{printf "%d", strtonum($1)+strtonum($2)}')"
SEG1_START="$(echo "$GAP_INFO" | awk 'NR==2{printf "%d", strtonum($1)}')"
if [ $((SEG1_START - SEG0_END)) -lt 32768 ]; then
  NEW_DATA="$(printf '0x%x' $(( ((SEG0_END + 65536 + 65535) / 65536) * 65536 )))"
  echo "  Adjusting .data segment start to $NEW_DATA for vita-elf-create..."
  link_elf "-Wl,-Tdata=$NEW_DATA"
fi

arm-vita-eabi-size "$B/re3.elf"

cp "$B/re3.elf" "$B/re3.unstripped.elf"
arm-vita-eabi-strip -g "$B/re3.elf"
vita-elf-create "$B/re3.elf" "$B/re3.velf"
vita-make-fself -c -s -na "$B/re3.velf" "$B/eboot.bin"
ls -lh "$B/re3.elf" "$B/eboot.bin"

echo "[4/4] Packaging LiveArea and VPK..."
if [ -f "$HERE/vita/make_livearea.py" ]; then
  PY="${LIVEAREA_PY:-/root/re3_venv/bin/python}"
  [ -x "$PY" ] || PY=python3
  "$PY" "$HERE/vita/make_livearea.py" "$GAME_DIR" "$SYS"
fi

vita-mksfoex -s TITLE_ID=RE3V00001 -d ATTRIBUTE2=12 "Resident Evil 3" "$B/param.sfo"

vita-pack-vpk -s "$B/param.sfo" -b "$B/eboot.bin" \
  -a "$SYS/icon0.png=sce_sys/icon0.png" \
  -a "$SYS/livearea/contents/bg.png=sce_sys/livearea/contents/bg.png" \
  -a "$SYS/livearea/contents/startup.png=sce_sys/livearea/contents/startup.png" \
  -a "$SYS/livearea/contents/template.xml=sce_sys/livearea/contents/template.xml" \
  "$OUT_VPK"

ls -lh "$OUT_VPK"
echo "DONE: $OUT_VPK"
