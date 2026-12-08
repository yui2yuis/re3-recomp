# PS Vita Win32 Static Recompilation (`pcrecomp` + `vitaGL`) — AI-Agent Porting & Optimization Specification

> **Audience**: Autonomous AI coding agents porting 32-bit x86 Win9x/DirectDraw/Direct3D6 PC games (e.g., *Resident Evil 3*, *The War of Genesis Side Story: The Tempest*) to PlayStation Vita (ARMv7-A Cortex-A9 + PowerVR SGX543MP4+).
> **Mode**: Deterministic engineering invariants, failure-mode lookup tables, and repeatable profiler-driven optimization loops. Follow MUST/NEVER rules strictly.

---

## 1. Hardware Target & Non-Negotiable Invariants

| Parameter | Value / Rule | Rationale |
| :--- | :--- | :--- |
| CPU | Quad-core ARM Cortex-A9 (3 user cores: Core 0, 1, 2), NEON + VFPv3-D32, **no hardware `SDIV`/`UDIV`** | Always link `vita_fastops.c` with `-Wl,--wrap=__aeabi_{u,}idiv{,mod}` (~3.2× faster integer division). |
| Clocks | **Stock 333 MHz ARM / 111 MHz GPU ONLY** | **NEVER** call `scePowerSetArmClockFrequency` or `scePowerSetGpuClockFrequency`. Respect stock clocks and external plugins (PSVshell). |
| GPU | PowerVR SGX543MP4+ via `vitaGL`, `SCE_GXM_MULTISAMPLE_4X` | Hardware 4× MSAA is on-chip tile-resolved (near-zero frame cost). |
| Display | Native `960×544`; 4:3 viewport `x=117, y=0, w=726, h=544` | Enforce hardware `GL_SCISSOR_TEST` + black pillarbox clear masks. |
| RAM Mode | `vita-mksfoex -d ATTRIBUTE2=12` (extended high-mem mode) | Unlocks extra user LPDDR2 (~330 MB usable). |
| Stack / Heap | `sceUserMainThreadStackSize = 6 MiB`, `_newlib_heap_size_user = 48 MiB` | Leaves contiguous LPDDR2 for `eboot.bin` + `vitaGL` pools + `hle_mem_init()` guest `MemBlock`. |
| Init Order | `hle_mem_init()` → `recomp_host_init()` → `vita_present_open()` (`vglInitExtended`) → `vita_input_init()` → `recomp_host_boot_permissive()` | Reversing `hle_mem_init()` and `vglInitExtended()` fragments LPDDR2 and causes guest MemBlock allocation failure. |
| Release Logging | `-DRECOMP_VITA_ENABLE_LOG=0` (default) | Release VPK MUST NOT create/open `ux0:data/<game>/*.log`, call `sceIoSync`, or spawn the 500 Hz `[hot]` sampler thread. |

### 1.1 Static 3-Core Thread Affinity Contract (CRITICAL)

```text
Core 0 (SCE_KERNEL_CPU_MASK_USER_0) : Main guest execution thread + vitaGL draw submission (glDrawArrays / vglSwapBuffers)
Core 1 (SCE_KERNEL_CPU_MASK_USER_1) : Dedicated async/parallel helper workers ONLY (pl_mpeg ring prefetch, MS-ADPCM 50/50 split)
Core 2 (SCE_KERNEL_CPU_MASK_USER_2) : vitaGL garbage collector / GPU command thread ONLY — vglSetupGarbageCollector(0x10000100, SCE_KERNEL_CPU_MASK_USER_2)
```

- **NEVER** pin generic Win32 `CreateThread` workers to `SCE_KERNEL_CPU_MASK_USER_2` or `USER_1 | USER_2`. Contending with `vitaGL`'s Core-2 GPU/GC thread drops 3D frame rate catastrophically (measured: `29.0 fps → 17.7 fps` in multi-entity scenes).
- **NEVER** wrap synchronous main-thread file/archive I/O (`ReadFile`, `CreateFileA`, archive block reads) in `hle_block_begin()` / `hle_block_end()`. `host_lite.c`'s `hand_wait()` incurs a ~2 ms condvar wakeup per handoff (measured: `113 ms → 1130 ms` boot regression). Reserve `hle_block_begin/end` strictly for blocking waits (`vglSwapBuffers`, `Sleep`, `WaitForSingleObject`).

### 1.2 Mandatory Toolchain & Linker Invariants

1. **Compiler Flags**:
   - Lifted x86 C (`gen/c/*.c`): `-O2 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -fno-strict-aliasing -fwrapv -fno-math-errno -w` (`-O3` explodes code size & compile time with minimal gain on lifted x86).
   - Runtime (`win32hle` + `runtime/*.c`): `-O3 -ffast-math` (except `vita_fastops.c`, which enforces `#pragma GCC optimize("O2,no-fast-math")` for exact 53-bit IEEE-754 double integer division).
   - Required `pcrecomp` defines:
     `-DHLE_NO_METAL -DRECOMP_X87_RING -DRECOMP_LOCAL_REGS -DRECOMP_X87_LOCAL -DRECOMP_LOCAL_MEMBASE -DRECOMP_RESOLVE_CACHE=4096 -DRECOMP_NO_ICALL_TRACE -DRECOMP_ICALL_SITE_CACHE`.
2. **emutls TLS Force-Link Invariant**:
   - VitaSDK's `libgcc` uses weak references to `pthread_*` inside `__gthread_active_p()`. Without forcing them into the link, `__gthread_active_p()` returns `0` and every `__thread` variable (`g_ms`, `g_tls`, `g_scr_*`) silently collapses into a single global across all threads!
   - **MUST** pass to `arm-vita-eabi-g++`:
     `-Wl,-u,pthread_cancel -Wl,-u,pthread_key_create -Wl,-u,pthread_getspecific -Wl,-u,pthread_setspecific -Wl,-u,pthread_once -Wl,-u,pthread_mutex_init -Wl,-u,pthread_mutex_lock -Wl,-u,pthread_mutex_unlock`.
   - Verify via `arm-vita-eabi-nm <elf> | grep ' T pthread_cancel$'`.
3. **`vita-elf-create` 32 KB Segment Gap Invariant**:
   - `vita-elf-create` appends SCE metadata at the end of `LOAD` segment 0. If `(seg1.vaddr - (seg0.vaddr + seg0.memsz)) < 32768`, `vita-elf-create` aborts.
   - `build_vita.sh` MUST inspect `arm-vita-eabi-readelf -l`, and if `< 32768`, re-link with `-Wl,-Tdata=<64KB-aligned(seg0_end + 65536)>`.

---

## 2. Failure-Mode & Root-Cause Diagnostic Table

| Symptom on PS Vita | Root Cause | Deterministic Fix |
| :--- | :--- | :--- |
| Freeze / black screen during boot before frame 1 | `vglInitExtended()` called before `hle_mem_init()`, or `vglSwapBuffers` not called once immediately to dismiss vitaGL bootstrap, or missing `fflush`+`sceIoSync` hides crash site | Enforce Section 1 init order; clear+`vglSwapBuffers(GL_FALSE)` inside `vita_present_open()`; enable `RECOMP_VITA_ENABLE_LOG=1` to isolate last `log_boot` checkpoint. |
| Random crash / corrupted guest registers on multi-threaded games | `__gthread_active_p() == 0` collapsed `__thread` TLS into globals | Verify all 8 `-Wl,-u,pthread_*` flags in link step and `T pthread_cancel` in `nm`. |
| `11–20 ms` frame spikes (`[vita] slow texup`) on dynamic `1024×1024` texture pages | `vitaGL`'s `glTexSubImage2D` checks a 4-frame GPU hazard (`cmp r2, #4` in `libvitaGL.a`) and reallocates + copies the entire 2 MB texture on CPU | Split `1024×1024` atlases into **16 independent `256×256` `GLuint` tiles** (`128 KB/tile`) uploaded via `glTexImage2D` (orphaned asynchronously by Core-2 GC). |
| 1-frame black flash / blink on camera or scene transitions | Game submits Z-only `Clear` (no color clear, 0 tris) or empty `Flip` between rooms, or `pump_hook` presents a stale 2D primary surface during load stalls | Suppress `Flip` when `g_frame_has_3d && !g_frame_has_color`; suppress empty transitions when `!g_flip_back_dirty`; block `!flip` 2D pump once 3D is active unless `dd_seq`/`gdi_seq` advanced. |
| Pixels bleeding into left/right 4:3 black pillarboxes | PowerVR guard-band rasterization or `glClear` without scissor | Enable `GL_SCISSOR_TEST` matching `g_vp_*` on every 2D/3D draw; run `draw_43_pillarbox_masks()` before `vglSwapBuffers`. |
| Thin dark seam lines between adjacent 2D UI/background tiles | Non-integer `640×480 → 726×544` scaling samples neighbor atlas texels | Force `GL_NEAREST`, force `GL_CLAMP_TO_EDGE` when UVs ∈ `[-0.01, 1.01]`, and apply `0.5f / tex_size` half-texel UV inset on axis-aligned 2D quads (`inset_2d_sprite_uv`). |
| `800+ ms` stall when opening MPEG-1 movies + choppy playback | `plm_probe(5 MB)` + `plm_get_duration()` seeks to EOF on slow `ux0:` SD card; single-core IDCT starves Core 0 | Use `vita_movie_plm.c`: `256 KB` `setvbuf`, `64 KB` probe (fallback `256 KB`), skip `plm_get_duration()`, decode in Core-1 6-frame YUV420 ring + NEON YUV→RGB565. |
| `50–150 ms` hitch on room transitions / door loads | Repeated small `ReadFile` calls on archive files + synchronous MS-ADPCM decoding | Enable `8 × 128 KB` (`1 MB`) LRU read-ahead cache in `kernel32_ext.c` + `vita_audio_acm.c` (`ssat` + Core-1 50/50 split + 12-slot LRU PCM cache). |
| `-Wl,--wrap=sub_XXXXXXXX` compiles & links, but profiler still shows `0x00XXXXXX` hot | **Intra-TU call**: GCC ARM `--wrap=sym` ONLY redirects cross-object calls; calls within the same `gen/c/chunk_N.c` jump directly to `sub_XXXXXXXX` | Use Ghidra xrefs / grep `gen/c/*.c` to find the **cross-TU caller** and wrap that caller (or split the callee into its own TU). |
| L2 cache thrashing / lower FPS after toggling `vitaGL` memory option | `vglUseCachedMem(GL_TRUE)` flushes/invalidates Cortex-A9 L2 cache on every vertex/texture submit | **NEVER** call `vglUseCachedMem(GL_TRUE)`. Keep default uncached GPU pools (`2 MB` vertex pool, `16 MB` VRAM pool). |

---

## 3. Profiler-Driven Optimization Loop ("Wave Methodology")

Execute optimization in numbered **Waves** until real hardware meets target FPS (e.g., `≥ 28.5 avg fps`, `> 90% ≥ 25 fps` at stock `333/111 MHz` clocks):

### Step A — Build Instrumentation VPK
```bash
RECOMP_VITA_ENABLE_LOG=1 ./build_vita.sh
```
This activates:
- **1-second `[perf]` breakdown**: `fps`, `ms/f` split into `logic`, `bg2d`, `d3d`, `gl3d`, `tex`, `swap`, plus `tris/f`, `cull`, `prims/f`, `batches/f`, `texup/f`, `sw/f`, `yld/f`.
- **500 Hz `[hot]` PC sampler** (`hot_sampler_thread`): samples `g_cur_func` every `2000 us` (~0.05% CPU) and prints `top5` guest VAs whenever `fps < 25.0 && logic_ms > 35.0`.

### Step B — Classify Bottleneck from `[perf]` Log
1. **`tex > 3 ms/f` or `[vita] slow texup`**: Fix texture pipeline first (16× `256×256` tiles, NEON 16-bit format conversion, dirty-rect tracking, colorkey slot split).
2. **`bg2d > 2 ms/f` or `sw > 0`**: Intercept full-screen DirectDraw blits in `on_surf_blit()` (zero CPU memcpy), ensure render target is flagged as display surface so `d3d_raster` SW fallback isn't hit.
3. **`d3d + gl3d > 8 ms/f` or `batches/f > 250`**: Hoist `batch_key_t` comparison out of inner triangle loop, cache redundant GL state (`gl_cache_t`), use 1-pass `GL_FUNC_REVERSE_SUBTRACT`, cull offscreen triangles before vertex emission.
4. **`logic > 20 ms/f` (dominant case after GPU offload)**: Inspect `[hot] top5` guest VAs and enter **Section 4 (Ghidra MCP Hotspot Replacement)**.
5. **Transient dips during room/scene loads**: Check file I/O (`kernel32_ext.c` `8×128 KB` LRU read-ahead), audio decode (`vita_audio_acm.c` Core-1 + LRU), and background decompression (wrap JPEG/LZSS/RLE with `libturbojpeg` / native C + filename LRU cache).

### Step C — Implement Wave Changes & Static Pre-Flight Verification
Before every real-hardware test, run automated ELF/VPK verification (Section 7). **Never** ship a VPK without verifying symbol wrapping, `pthread_cancel`, zero `scePowerSet*`, and `zipfile.testzip() == None`.

### Step D — Compare Real-Hardware Log & Commit or Revert
Quantify every Wave by parsing `[perf]` lines (mean FPS, `% >= 29 fps`, `% >= 25 fps`, p95 `logic_ms`, `slow texup` count). **Immediately revert** any experiment that regresses median/p95 frame time or boot latency (as verified in Wave 10 → 10b).

---

## 4. Ghidra MCP → `-Wl,--wrap=sub_XXXXXXXX` Native Replacement Rules

When `[hot]` flags a guest function `0x00XXXXXX` (typically `> 4%` of slow samples):

1. **Inspect with Ghidra MCP** (prefer exact disassembly over decompiler guesses for bit-level loops):
   - Call `force_decompile(address="0x00XXXXXX")` + `disassemble_function(address="0x00XXXXXX")`.
   - Determine calling convention (`__cdecl`, `__stdcall`, `__thiscall`, `__fastcall`, or custom register-passing).
   - Check stack cleanup: `RET N` pops `4 + N` bytes from `g_esp`; `RET` (`__cdecl`) pops `4` bytes.
   - Check live register outputs (`g_eax`, sometimes `g_edx`, rarely flags — verify callers in lifted `gen/c/*.c`!).
2. **Check Intra-TU Call Hazard**:
   - Grep `gen/c/*.c` for `sub_00XXXXXX(`.
   - If the hot callsite is in the **same `.c` file** as `void sub_00XXXXXX(void)`, `--wrap=sub_00XXXXXX` will NOT intercept that call! Wrap its cross-TU caller instead.
3. **Write Native ARMv7 / NEON Implementation** in `game/vita_fastgame.c`:
   - Access guest memory via `g_mem_base + guest_va` (guard against NULL / out-of-range pointers).
   - Preserve exact fixed-point rounding, saturation (`__asm__("ssat ...")`), endianness, and struct field offsets.
   - Replace software JPEG/DCT with `libturbojpeg`, CRC32 with 256-entry LUT, CRT `memcpy`/`memset`/`strcmp`/`sin`/`cos`/`sqrt` with native libc / `libmathneon`, and inner vertex/matrix/sprite blits with ARMv7 NEON intrinsics (`<arm_neon.h>`).
4. **Register & Verify**:
   - Add `-Wl,--wrap=sub_00XXXXXX` to `WRAP_FLAGS` in `build_vita.sh` / `CMakeLists.txt`.
   - Verify `arm-vita-eabi-nm <unstripped.elf> | grep ' T __wrap_sub_00XXXXXX'` returns `1`.

---

## 5. `vitaGL` DirectDraw / Direct3D6 Pitfalls & Patterns

1. **Shader Compiler Setup**: Call `vglSetupRuntimeShaderCompiler(SHARK_OPT_UNSAFE, GL_TRUE, GL_TRUE, GL_TRUE)` + `vglWaitVblankStart(GL_TRUE)` + `vglSetupGarbageCollector(0x10000100, SCE_KERNEL_CPU_MASK_USER_2)` BEFORE `vglInitExtended`.
2. **VRAM & Vertex Pool Sizing**: `vglInitExtended(2*1024*1024, 960, 544, 16*1024*1024, SCE_GXM_MULTISAMPLE_4X)`. Setting vertex pool `0` forces per-draw heap allocation & GC stalls.
3. **30 FPS Cap**: `eglSwapInterval(EGL_NO_DISPLAY, 2)` provides hardware VBlank pacing with zero CPU spinwait.
4. **1-Pass Subtractive Blending**: Use `glBlendEquation(GL_FUNC_REVERSE_SUBTRACT)` + `glBlendFunc(GL_ONE, GL_ONE)` (or `GL_SRC_ALPHA, GL_ONE`) — avoids multi-pass FBO readback.
5. **Scissor Overwrite Rule**: `glClear` respects `GL_SCISSOR_TEST`! Before full-screen pillarbox clear (`0, 0, 960, 544`), `glDisable(GL_SCISSOR_TEST)`; before every 2D quad and 3D batch, re-enable `GL_SCISSOR_TEST` with `(g_sc_x, g_sc_y, g_sc_w, g_sc_h)`.
6. **Color-Key Dual-Slot Texture Cache**: Store `gl_tex[2]` per `surf_t` (`[0]` opaque, `[1]` color-keyed alpha=0) so toggling `D3DRENDERSTATE_COLORKEYENABLE` on the same atlas page never triggers texture re-upload.
7. **Triple-Buffered 2D Background Ring**: Cycle `g_bg_tex[3]` on 2D full-screen uploads so the CPU never mutates a texture the PowerVR GPU is still scanning.

---

## 6. Win9x / DirectDraw PC Game Porting Checklists (e.g., *The Tempest* / 1998–2001 RPGs)

### 6.1 Filesystem, Archive & CD-ROM Checklist
- [ ] Mount `C:\` to `ux0:data/<game_tag>` via `hle_set_drive('c', g_dir)` and rely on `hle_path.c` case-insensitive path folding.
- [ ] Keep `kernel32_ext.c`'s `8 × 128 KB` LRU read-ahead cache active on read-only regular files (`HFILE_RA_SZ = 131072`, `HFILE_RA_SLOTS = 8`).
- [ ] **CD-ROM Checks**: Shim `GetDriveTypeA` → return `DRIVE_CDROM (5)` for the expected drive letter (e.g. `D:\`) mapped to `ux0:data/<game_tag>/cd/` (or `g_dir`); shim `GetVolumeInformationA` to return the expected volume label if the game checks disc labels.
- [ ] **Registry / INI**: Auto-generate default `.ini` or registry keys (`RegOpenKeyExA`/`RegQueryValueExA`) pointing install/CD paths to `C:\` and forcing `640×480` 16-bit RGB565 (or 8-bit palettized) fullscreen mode.

### 6.2 Audio Checklist (WAV, MS-ADPCM, MIDI, CD-DA)
- [ ] **DirectSound / PCM WAV**: Handled by `win32hle/dsound.c` + SDL2 Vita audio backend.
- [ ] **MS-ADPCM (`msacm32.dll`)**: Register `vita_msacm_shims` from `runtime/vita_audio_acm.c` (ARMv7 `ssat` + Core-1 worker + 12-slot LRU cache).
- [ ] **Redbook CD-DA (`mciSendCommandA` / `mciSendStringA` / `auxGetVolume`)**: Intercept `MCI_OPEN` / `MCI_PLAY` (`track N`) and stream user-ripped `ux0:data/<game_tag>/bgm/trackNN.ogg` (or `.wav`) into `hle_audio_stream_*`.
- [ ] **MIDI (`midiOutOpen` / `mciSendStringA("play *.mid")`)**: Either stub cleanly returning `MMSYSERR_NOERROR` (so music loops never stall waiting for `MM_MCINOTIFY`) or route to TinySoundFont/FluidLite on Core 1.

### 6.3 2-Byte CJK / Korean (CP949 / EUC-KR) & Shift-JIS Text / GDI Font Checklist
- [ ] **Codepage Queries**: Shim `GetACP()` → `949` (Korean) / `932` (Japanese) / `950` (Traditional Chinese) as required by the target binary; shim `IsDBCSLeadByte` / `IsDBCSLeadByteEx` (`c >= 0x81 && c <= 0xFE` for CP949; `(c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC)` for Shift-JIS).
- [ ] **`MultiByteToWideChar` / `WideCharToMultiByte`**: Implement or table-map CP949 ↔ UTF-16LE if the engine converts strings before rendering or file lookup.
- [ ] **GDI Bitmap Text (`TextOutA`, `ExtTextOutA`, `DrawTextA`, `GetTextExtentPoint32A`)**:
  - Many late-90s Korean Win9x games draw dialogue directly onto a DirectDraw surface's `GetDC()` using `TextOutA` with `Gulim`/`Dotum`/`Batang` (`12–16 px`).
  - Provide a fast bitmap font atlas (e.g., 16×16 KS X 1001 / CP949 Hangul + 8×16 ASCII glyph table in RAM, ~120 KB total) inside `gdidc.c` so `TextOutA` blits crisp 1-bpp/AA glyphs directly into the RGB555/RGB565/8-bit `surf_t` without FreeType per-frame stalls.
  - Ensure `GetTextExtentPoint32A` counts DBCS lead+trail byte pairs as 1 full-width glyph (`12–16 px`), NOT 2 ASCII glyphs, or dialogue boxes will wrap/clip incorrectly!
- [ ] **Custom Game Bitmap Fonts (Johab / Wansung `.fnt` / `.han`)**: Usually work natively once lifted; profile with `[hot]` and wrap the inner glyph-blit loop in native C if dialogue scenes drop frames.

### 6.4 DirectDraw 2D / 8-bit Palettized / Mouse-to-Touch Checklist
- [ ] **8-bit Palettized (`IDirectDrawPalette::SetEntries`)**: Mark primary/back surfaces dirty on palette fade-in/fade-out (`gen++`) so `d3d_vitagl.c` re-converts LUT→RGB565 even when pixel indices didn't change!
- [ ] **DirectDraw Software Blits + Color-Key**: For 2D-heavy games (SRPG/RPG isometric maps), intercept hot `Blt`/`BltFast` loops or wrap the engine's sprite blitter with NEON 16-bit masked copy (`vceq_u16` + `vbsl_u16`).
- [ ] **Mouse-to-Touch (`vita_input_pad_touch.c`)**:
  - Enable `VITA_ENABLE_TOUCH_MOUSE=1` and link `-lSceTouch_stub`.
  - Wire `vita_inject_mouse_move(gx, gy)` and `vita_inject_mouse_button(btn, down, gx, gy)` into `user32.c` (`WM_MOUSEMOVE`, `WM_LBUTTONDOWN/UP`, `WM_RBUTTONDOWN/UP`, `GetCursorPos`, `GetAsyncKeyState(VK_LBUTTON/VK_RBUTTON)`) AND `dinput.c` (if the game reads DirectInput mouse).
  - Map Vita `1920×1088` front touch through `vita_present_get_viewport(&vx, &vy, &vw, &vh)` so 4:3 pillarboxed taps (`x ∈ [117, 842]`) map 1:1 to guest pixels `[0, GUEST_W-1] × [0, GUEST_H-1]`, while rejecting touches on the black margins.
  - Provide optional Right-Stick virtual cursor + Cross/Circle click fallback for precision UI buttons.

---

## 7. Automated Pre-Release Verification Gate

Run ALL checks below before releasing any VPK or pushing to GitHub:

```bash
ELF=build/vita/<game>.unstripped.elf
VPK=<game>_vita.vpk
NM=$VITASDK/bin/arm-vita-eabi-nm

# 1. Release build MUST contain ZERO log-file creation / profiler strings & symbols
! strings "$ELF" | grep -E "re3_%04u|%04u%02u%02u|\[perf\]|\[hot\]|slow texup"
! $NM "$ELF" | grep -E "hot_sampler|freopen|scePowerSet"

# 2. Mandatory VitaSDK TLS & wrapper symbols MUST exist
$NM "$ELF" | grep -q " T pthread_cancel$"
$NM "$ELF" | grep -q " T __wrap___aeabi_uidiv$"

# 3. VPK archive integrity MUST pass
python3 -c "import zipfile, sys; z=zipfile.ZipFile('$VPK'); assert z.testzip() is None; print('VPK OK:', z.namelist())"

# 4. Repository MUST contain ZERO copyrighted game assets, lifted C, or binaries
! git ls-files | grep -iE '\.(exe|dll|dat|bin|emd|pld|tim|pix|adt|rofs|snd|bgm|wav|mp3|mpg|vpk|self|velf|elf|o|a|log)$|^(gen|build|re3|data|zmovie|saves)/'
```

If every command exits `0`, the release VPK and repository are verified clean.
