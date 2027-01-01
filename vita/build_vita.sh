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
ENABLE_DIAG_LOG="${RE3_VITA_ENABLE_DIAG_LOG:-$ENABLE_LOG}"
ENABLE_SNAP="${RE3_VITA_ENABLE_SNAP:-0}"
ENABLE_PERF="${RE3_VITA_ENABLE_PERF:-$ENABLE_LOG}"
ENABLE_HOT="${RE3_VITA_ENABLE_HOT:-$ENABLE_LOG}"
APP_VER="${APP_VER:-01.00}"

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
  -DRE3_VITA_ENABLE_DIAG_LOG=$ENABLE_DIAG_LOG \
  -DRE3_VITA_ENABLE_SNAP=$ENABLE_SNAP \
  -DRE3_VITA_ENABLE_PERF=$ENABLE_PERF \
  -DRE3_VITA_ENABLE_HOT=$ENABLE_HOT \
  -DRECOMP_CALL_RING \
  -DRECOMP_X87_RING -DRECOMP_LOCAL_REGS -DRECOMP_X87_LOCAL -DRECOMP_LOCAL_MEMBASE \
  -DRECOMP_RESOLVE_CACHE=4096 -DRECOMP_NO_ICALL_TRACE -DRECOMP_ICALL_SITE_CACHE"

# Invalidate cached runtime objects when logging/profiler flags change
FLAGS_STAMP="$B/.log_flag"
FLAGS_KEY="log=${ENABLE_LOG}:diag=${ENABLE_DIAG_LOG}:snap=${ENABLE_SNAP}:perf=${ENABLE_PERF}:hot=${ENABLE_HOT}"
if [ ! -f "$FLAGS_STAMP" ] || [ "$(cat "$FLAGS_STAMP")" != "$FLAGS_KEY" ]; then
  rm -f "$OBJ"/rt_*.o
  printf '%s' "$FLAGS_KEY" > "$FLAGS_STAMP"
fi

NEWEST_H="$(ls -t "$HLE"/*.h "$R32"/*.h "$HERE/vita"/*.h 2>/dev/null | head -1 || true)"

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
  "$HERE/vita/re3_cheats.c"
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

WRAP_SUBS=(
  sub_004F0520
  sub_004F0550
  sub_004EFBDC
  sub_004EFFC5
  sub_00419050
  sub_00419E90
  sub_0041AB50
  sub_0041B140
  sub_0041BB50
  sub_00418A30
  sub_0041C5C0
  sub_00507970
  sub_00507990
  sub_00507A20
  sub_00507BD0
  sub_00507DF0
  sub_00507E00
  sub_00415C40
  sub_00415A20
  sub_0041BBA0
  sub_00419470
  sub_00412010
  sub_00412940
  sub_00412D50
  sub_00412DC0
  sub_00422A10
  sub_004232A0
  sub_00423420
  sub_00431800
  sub_00431F60
  sub_004320F0
  sub_00434940
  sub_004203D0
  sub_0040A5D0
  sub_0040B1A0
  sub_0040B3E0
  sub_0040B6F0
  sub_0040B710
  sub_0040BEB0
  sub_0040C040
  sub_0040C410
  sub_0040C760
  sub_0040CB70
  sub_0040D080
  sub_0040D1D0
  sub_0040E0E0
  sub_0040E4B0
  sub_0040E7C0
  sub_0041F6A0
  sub_00422310
  sub_004227C0
  sub_004FA700
  sub_004FAD80
  sub_004FF420
  sub_004FF930
  sub_00500A00
  sub_00500C90
  sub_00502800
  sub_00502900
  sub_00502C00
  sub_005064D0
  sub_005071B0
  sub_00502FE0
  sub_004DAE30
  sub_004DB0D0
  sub_004DBAE0
  sub_0044F1D0
  sub_0044DAB0
  sub_0042F220
  sub_00442D00
  sub_00445700
  sub_00469970
  sub_004696D0
  sub_00469A90
  sub_00469B20
  sub_00468770
  sub_0040A490
  sub_00411560
  sub_004110F0
  sub_00453050
  sub_0040DB10
  sub_0040F160
  sub_00418780
  sub_00424FC0
  sub_004337A0
  sub_00433C10
  sub_00434070
  sub_00434360
  sub_00434730
  sub_00434AA0
  sub_00434C20
  sub_004351A0
  sub_00507440
  sub_00507520
  sub_00507750
  sub_00507800
  sub_00507BF0
  sub_00507C50
  sub_00507C70
  sub_00507E30
  sub_00507E40
  sub_00507E50
  sub_00507E60
  sub_00507EA0
)

GEN_WRAP="$B/gen_wrapped"
WRAP_LIST="$B/.wrap_list"
mkdir -p "$GEN_WRAP"
NEW_WRAP_CONTENT="$(printf '%s\n' "${WRAP_SUBS[@]}" | sort)"
if [ ! -f "$WRAP_LIST" ] || [ "$(cat "$WRAP_LIST")" != "$NEW_WRAP_CONTENT" ]; then
  printf '%s\n' "$NEW_WRAP_CONTENT" > "$WRAP_LIST"
fi

echo "[2/4] Preparing wrapped lifted copies (gen/c untouched) and compiling ($OPT_GEN)..."
python3 - "$GEN" "$GEN_WRAP" "$WRAP_LIST" << 'PY'
import os, re, sys
gen_dir, out_dir, wrap_list_path = sys.argv[1], sys.argv[2], sys.argv[3]
with open(wrap_list_path) as f:
    wraps = set(line.strip() for line in f if line.strip())
wrap_mtime = os.path.getmtime(wrap_list_path)
pat_macro = re.compile(r"\b(RECOMP_CALL|RECOMP_CALL_K|RECOMP_CALL_SS|RECOMP_TAIL)\(\s*(sub_[0-9A-Fa-f]{8})\b")
pat_bare  = re.compile(r"(?<![A-Za-z0-9_])(sub_[0-9A-Fa-f]{8})\(\);")

for name in sorted(os.listdir(gen_dir)):
    if not (name.startswith("recomp_0") and name.endswith(".c")):
        continue
    src = os.path.join(gen_dir, name)
    dst = os.path.join(out_dir, name)
    if os.path.exists(dst) and os.path.getmtime(dst) >= max(os.path.getmtime(src), wrap_mtime):
        continue
    with open(src, "r") as f:
        text = f.read()
    used = set()
    def repl_macro(m):
        sym = m.group(2)
        if sym in wraps:
            used.add(sym)
            return f"{m.group(1)}(__wrap_{sym}"
        return m.group(0)
    def repl_bare(m):
        sym = m.group(1)
        if sym in wraps:
            used.add(sym)
            return f"__wrap_{sym}();"
        return m.group(0)
    text = pat_macro.sub(repl_macro, text)
    text = pat_bare.sub(repl_bare, text)
    if used:
        decls = "".join(f"extern void __wrap_{s}(void);\n" for s in sorted(used))
        text = decls + text
    with open(dst, "w") as f:
        f.write(text)
    print(f"  WRAP {name} ({len(used)} wrapped targets)")
PY

GEN_OBJS=()
PIDS=()
for f in "$GEN"/*.c; do
  bn="$(basename "$f")"
  src="$f"
  if [[ "$bn" == recomp_0*.c ]]; then
    src="$GEN_WRAP/$bn"
  fi
  o="$OBJ/gen_$(basename "$f" .c).o"
  GEN_OBJS+=("$o")
  compile "$src" "$o" "$OPT_GEN -include recomp_funcs.h" gen &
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
    "${WRAP_SUBS[@]/#/-Wl,--wrap=}" \
    -lvitaGL -lvitashark -lSceShaccCgExt -ltaihen_stub -lSceShaccCg_stub \
    -lSceKernelDmacMgr_stub -lSceRtc_stub -lturbojpeg -lmathneon \
    $SDL2_LIBS -lpthread -lm
}

link_elf
# Ensure at least 32 KB gap between LOAD seg0 and LOAD seg1 so vita-elf-create
# always has room to append SCE metadata at the end of segment 0.
GAP_INFO="$(arm-vita-eabi-readelf -l "$B/re3.elf" | awk '/LOAD/{print $3, $6}')"
SEG0_VADDR="$(echo "$GAP_INFO" | awk 'NR==1{print $1}')"
SEG0_MEMSZ="$(echo "$GAP_INFO" | awk 'NR==1{print $2}')"
SEG1_VADDR="$(echo "$GAP_INFO" | awk 'NR==2{print $1}')"
SEG0_END=$((SEG0_VADDR + SEG0_MEMSZ))
SEG1_START=$((SEG1_VADDR))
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

vita-mksfoex -s TITLE_ID=RE3V00001 -s APP_VER="$APP_VER" -d ATTRIBUTE2=12 "Resident Evil 3" "$B/param.sfo"

vita-pack-vpk -s "$B/param.sfo" -b "$B/eboot.bin" \
  -a "$SYS/icon0.png=sce_sys/icon0.png" \
  -a "$SYS/livearea/contents/bg.png=sce_sys/livearea/contents/bg.png" \
  -a "$SYS/livearea/contents/startup.png=sce_sys/livearea/contents/startup.png" \
  -a "$SYS/livearea/contents/template.xml=sce_sys/livearea/contents/template.xml" \
  "$OUT_VPK"

ls -lh "$OUT_VPK"
echo "DONE: $OUT_VPK"
