# Resident Evil 3 — PS Vita 정적 재컴파일 포트 (`re3-recomp` / Vita)

1999년 PC판 **Resident Evil 3: Nemesis (GOG 버전)**를 Win32 x86 정적 재컴파일(`pcrecomp`)과 **`vitaGL` 하드웨어 가속**으로 PlayStation Vita 네이티브 ARMv7 코드로 이식한 비공식 팬 포트입니다.

> [!IMPORTANT]
> **AI 지원 개발(Vibe Coding) 안내**
> 이 PS Vita 포트는 AI 코딩 에이전트를 활용한 **"바이브 코딩(Vibe Coding)"** 방식으로 개발되었습니다. 소스 코드의 대부분은 AI가 작성했으며, 사람(개발자)은 **PS Vita 실기 테스트, 실기 로그 기반 성능 프로파일링, Ghidra 리버스 엔지니어링 방향 설정, 회귀 판단 및 최종 검수**를 직접 주도했습니다.

> [!WARNING]
> **저작권 및 에셋 미포함 안내**
> 이 저장소에는 런타임 소스 코드, 빌드 스크립트, 패치, 도구만 들어 있습니다. 원작 게임 파일·실행 파일(`Bio3_PC.exe`, `ResidentEvil3.exe`)·게임 데이터(`.dat`, `.emd`, `.tim`, `zmovie/` 등)·리프트 C 코드(`gen/`)·빌드된 `.vpk`·로그 파일은 **일절 포함되지 않습니다.** Capcom과 무관하며, *Resident Evil*은 Capcom의 등록 상표입니다.

---

## 설치 및 배포 안내 (일반 사용자)

**직접 빌드할 필요가 없습니다.**

1. **[GitHub Releases](../../releases)** 페이지에서 미리 빌드된 **`re3_vita.vpk`**(로그 비활성화 릴리스 빌드)를 내려받아 VitaShell로 설치합니다.
2. 본인이 소유한 **GOG PC판 Resident Evil 3** 파일을 **`ux0:data/re3/`**에 복사합니다.
3. LiveArea에서 실행합니다.

Git 저장소에는 바이너리 VPK가 커밋되지 않으며, 배포용 VPK는 Releases 페이지에만 첨부됩니다. VPK 안에도 게임 데이터·게임 코드는 들어 있지 않습니다.

---

## 주요 특징

- **순정 클럭 30 FPS**: 오버클럭 호출 없이 기본 클럭(333 MHz ARM / 111 MHz GPU)에서 동작. 실기 측정 3D 평균 **28.5 FPS**, 25 FPS 이상 **93%**, 동영상 **30 FPS 고정**.
- **하드웨어 4× MSAA**, `GL_SCISSOR_TEST` 기반 4:3 필러박스(`726×544`, `x=117`).
- **`vitaGL` 2D/3D 파이프라인**: XYZRHW 삼각형 배칭, 16× `256×256` 타일 텍스처 캐싱, 1-패스 감산 블렌딩.
- **네이티브 ARMv7/NEON 핫스팟 60개** (`-Wl,--wrap=sub_*`): GTE, OT, JPEG(`libturbojpeg`), ROFS·CRC32, VFP 나눗셈.
- **듀얼코어 오디오/동영상**: `pl_mpeg` Core 1 프리페치, MS-ADPCM `ssat` + Core 1 병렬 + LRU 캐시, ROFS 1 MB LRU 리드어헤드.

---

## `ux0:data/re3/` 폴더 구조

```text
ux0:data/re3/
├── ResidentEvil3.exe    (또는 Bio3_PC.exe)
├── Rofs1.dat ... Rofs15.dat
├── bio3.ini             (없으면 자동 생성)
├── zmovie/              (*.dat 동영상)
└── saves/               (없으면 자동 생성)
```

---

## PS Vita 조작법

| PS Vita 입력 | 키보드 | 기능 |
| :--- | :---: | :--- |
| 십자키 / 왼쪽 스틱 | 방향키 | 이동 / 회전 |
| × | `Space` | 조사 / 결정 / 사격 |
| ○ / △ | `Z` | 달리기 / 취소 |
| □ | `V` | 보조 동작 |
| L / L2 | `B` | 조준 대상 전환 |
| R / R2 | `S` | 무기 조준 |
| Select | `M` | 지도 |
| Start | `X` | 상태창 / 스킵 |
| 오른쪽 스틱 / R3 | `Q` | 옵션 |

- **`Select + L`**: 화면 비율 순환 (`4:3` → `16:9 stretch` → `zoom`)
- `ux0:data/re3/re3.env`: `RE3_ASPECT=stretch|zoom`, `RE3_KEEP_INI=1`, `RE3_PADMAP=<VK 16개>`

---

## 소스에서 빌드하기 (WSL + VitaSDK)

이 저장소(`re3-recomp/`)는 상위 작업 폴더에 `deps/`와 `re3/`(게임 파일)가 있다고 가정합니다.

```bash
# 상위 작업 폴더 기준
mkdir -p deps
git clone https://github.com/sp00nznet/pcrecomp.git deps/pcrecomp
git -C deps/pcrecomp checkout c15bbe6
git -C deps/pcrecomp apply ../../re3-recomp/patches/pcrecomp-vita-all.patch
git clone https://github.com/phoboslab/pl_mpeg.git deps/pl_mpeg

# 본인 게임 실행 파일 리프트 (gen/ 은 git-ignored)
(cd re3-recomp && python3 tools/lift.py ../re3 ../deps/pcrecomp)

# 릴리스 VPK (RE3_VITA_ENABLE_LOG=0 기본값) → ../re3_vita.vpk
sed -i 's/\r$//' re3-recomp/vita/build_vita.sh
./re3-recomp/vita/build_vita.sh

# (선택) 실기 프로파일링 로그 빌드
RE3_VITA_ENABLE_LOG=1 ./re3-recomp/vita/build_vita.sh
```

---

## AI 에이전트용 포팅 템플릿 (`vita_pcrecomp_template/`)

이 포트에서 실기 검증된 게임 독립적 런타임(`vitaGL` DirectDraw/D3D6 프레젠터, VFP 나눗셈, Core 1 `pl_mpeg`/MS-ADPCM 워커, 4:3 터치→마우스 매핑, 빌드 템플릿)과 최적화 절차를 정리했습니다. 다른 Win32 PC 게임(예: *창세기전 외전: 템페스트*)을 AI 코딩 에이전트와 함께 PS Vita로 이식할 때 [AGENT_PORTING_SPEC.md](vita_pcrecomp_template/AGENT_PORTING_SPEC.md)를 참고하세요.

---

## 크레딧 및 참고 프로젝트

- **[sp00nznet/pcrecomp](https://github.com/sp00nznet/pcrecomp)** — Win32 x86 정적 재컴파일 툴체인 및 `win32hle` 런타임
- **[Rinnegatamante/vitaGL](https://github.com/Rinnegatamante/vitaGL)** — PS Vita 하드웨어 OpenGL 래퍼
- **[vitasdk](https://github.com/vitasdk)** — PS Vita 오픈소스 툴체인
- **[phoboslab/pl_mpeg](https://github.com/phoboslab/pl_mpeg)** — 싱글 헤더 MPEG-1 디코더
- **[Rinnegatamante/recvx_vita](https://github.com/Rinnegatamante/recvx_vita)** — PS Vita 이식 구조 참고
- **[CTR-tools/CTR-ModSDK](https://github.com/CTR-tools/CTR-ModSDK)** — PS1 OT / 텍스처 캐싱 / 배칭 패턴 참고
- **[RetroWave64/re3-recomp](https://github.com/RetroWave64/re3-recomp)** — 원본 PC판 RE3 정적 재컴파일 프로젝트 (Android/AYN Thor 포트, MIT)

코드는 MIT 라이선스(`LICENSE`)를 따릅니다.
