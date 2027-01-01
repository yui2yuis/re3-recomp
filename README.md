# Resident Evil 3 — PS Vita 정적 재컴파일 포트 (v1.0.0)

1999년 PC판 **Resident Evil 3: Nemesis (GOG 버전)**를 Win32 x86 정적 재컴파일(`pcrecomp`)과 **`vitaGL` 하드웨어 가속**으로 PlayStation Vita 네이티브 ARMv7 코드로 이식한 비공식 팬 포트입니다.

> [!IMPORTANT]
> **AI 지원 개발(Vibe Coding) 안내**
> 이 PS Vita 포트는 AI 코딩 에이전트를 활용한 **"바이브 코딩(Vibe Coding)"** 방식으로 개발되었습니다. 소스 코드의 대부분은 AI가 작성했으며, 사람(개발자)은 **PS Vita 실기 테스트, 실기 로그 기반 성능 프로파일링, Ghidra 리버스 엔지니어링 방향 설정, 회귀 판단 및 최종 검수**를 직접 주도했습니다.

> [!WARNING]
> **저작권 및 에셋 미포함 안내**
> 이 저장소에는 런타임 소스 코드, 빌드 스크립트, 패치, 도구만 들어 있습니다. 원작 게임 파일·실행 파일(`Bio3_PC.exe`, `ResidentEvil3.exe`, `RE3_MERCE.exe`)·게임 데이터(`.dat`, `.emd`, `.tim`, `zmovie/` 등)·실행 파일에서 생성된 리프트 C 코드(`gen/`, `lifted/`)·빌드된 `.vpk`/`.elf`·로그 파일(`.log`)은 **일절 포함되지 않습니다.**
> Capcom과 무관한 비공식 프로젝트이며, *Resident Evil*은 Capcom의 등록 상표입니다. 합법적으로 구매한 PC판 게임이 반드시 필요합니다.

---

## 설치 및 실행 방법 (일반 사용자)

**직접 빌드할 필요가 없습니다.**

1. **[GitHub Releases](../../releases)** 페이지에서 **`v1.0.0`** 릴리스의 **`re3_vita.vpk`**(`RE3_VITA_ENABLE_LOG=0`, `APP_VER=01.00`)를 내려받아 VitaShell로 설치합니다.
2. 본인이 소유한 **GOG PC판 Resident Evil 3** 파일을 **`ux0:data/re3/`**에 복사합니다.
3. LiveArea에서 **Resident Evil 3**를 실행합니다.

> Git 저장소 자체에는 바이너리 VPK와 게임 데이터가 커밋되지 않으며, 배포용 VPK는 Releases 페이지에만 첨부됩니다. VPK 내부에도 게임 데이터나 원작 게임 코드는 들어 있지 않습니다.

### `ux0:data/re3/` 폴더 구조

```text
ux0:data/re3/
├── Bio3_PC.exe          (또는 ResidentEvil3.exe)
├── Rofs1.dat ... Rofs15.dat
├── bio3.ini             (없으면 자동 생성)
├── zmovie/              (*.dat 동영상)
└── saves/               (없으면 자동 생성)
```

---

## v1.0.0 주요 특징

- **순정 클럭 30 FPS 안정 구동**: 오버클럭 호출 없이 PS Vita 기본 클럭(333 MHz ARM / 111 MHz GPU)에서 동작하며, 그레이브 디거 보스전 및 폐기물 처리장 레일건 최종보스전까지 실기 완주 검증을 마쳤습니다. 레일건 발사 컷신(10 FPS, `0x00A61A54 = 6`)과 라이브 셀렉션(15 FPS, `0x00A61A54 = 4`) 같은 원작 스크립트의 의도된 슬로우 모션도 원본 그대로 재현합니다.
- **그래픽 파이프라인 (`vitaGL`)**:
  - 하드웨어 4× MSAA 및 `GL_SCISSOR_TEST` 기반 화면 비율 처리 (`4:3` 필러박스 `726×544` / `16:9` 스트레치 / `ZOOM`).
  - XYZRHW 삼각형 배칭, 컬러키 분리 타일 텍스처 캐싱, 1-패스 감산 블렌딩.
- **네이티브 ARMv7/NEON 핫스팟 래퍼 106개 (`WRAP_SUBS`)**:
  - PS1 GTE 행렬·스키닝·노멀 라이팅·정점 변환 루프, OT 프리패스/렌더러, `libturbojpeg` + NEON + 28슬롯 파일명 기반 LRU 배경 캐시, ROFS XOR/LZSS/CRC32, Bio3 PC 프레임스킵 비활성화, VFP 나눗셈.
- **듀얼코어 오디오/동영상 및 안정성**:
  - `pl_mpeg` Core 1 프리페치, MS-ADPCM `ssat` + Core 1 병렬 디코딩 + LRU 캐시, ROFS 리드어헤드.
  - DirectSound BGM PCM 버퍼를 안정적으로 수용하기 위한 128 MB newlib 힙(`_newlib_heap_size_user`).
  - 사운드 슬롯 인덱스 클램핑 및 OOM/예외/ESP 드리프트 진단 핸들러.
  - 릴리스 빌드(`RE3_VITA_ENABLE_LOG=0`)에서는 타임스탬프 로그·상세 진단 로그·스냅샷·프로파일러·핫스팟 샘플러가 모두 비활성화되어 오버헤드 없이 동작합니다.

### 인게임 게임 메뉴 (`Start`)

1. **`RESUME GAME`** — 게임으로 돌아갑니다.
2. **`RETURN TO TITLE`** — 확인 팝업(`[NO] / [YES]`) 및 안전 상태 검사(동영상 재생 중/방 로딩 중/세이브 중/이미 타이틀 화면 여부)를 통과하면, **오프닝 FMV를 건너뛰고 타이틀 화면으로 바로 복귀**합니다. (최초 부팅 오프닝 FMV와 인게임 FMV는 유지됩니다.)
3. **`ASPECT RATIO`** — `4:3` / `16:9` / `ZOOM` 화면 비율을 전환합니다.
4. **`CHEAT MENU`** — 아래 인게임 치트 메뉴를 엽니다.

### 인게임 치트 6종 (`Select + R` 또는 게임 메뉴)

모든 치트는 **부팅 시 OFF** 상태이며, 필요할 때 토글할 수 있습니다.

1. **`INFINITE HP (200)`** — 체력을 200으로 유지합니다.
2. **`CLEAR STATUS (NO POISON)`** — 독 등 상태 이상을 즉시 해제합니다.
3. **`AMMO CRAFT PROFICIENCY (MAX)`** — 탄약 조합 숙련도를 최대로 설정합니다(일반탄/강화탄 선택 유지).
4. **`RANK: 0 SAVES & FREEZE TIME`** — 세이브 횟수 0 및 플레이 타임을 정지합니다.
5. **`DOOR SKIP`** — 문 전환 연출을 스킵합니다(방 로딩 완료 대기 게이트 포함).
6. **`EAGLE 6.0: 100% CRIT (MAGNUM)`** — 이글 6.0 사격 시 매그넘 판정으로 100% 크리티컬이 적용됩니다.

---

## PS Vita 조작법

| PS Vita 입력 | 키보드 매핑 | 기능 |
| :--- | :---: | :--- |
| 십자키 / 왼쪽 스틱 | 방향키 | 이동 / 회전 |
| × | `Space` | 조사 / 결정 / 사격 |
| ○ | `Z` | 달리기 / 취소 / 회피 |
| □ | `V` | 보조 동작 |
| △ | `X` | 상태창 / 인벤토리 / 스킵 |
| L / L2 | `B` | 조준 대상 전환 |
| R / R2 | `S` | 무기 조준 |
| Select | `M` | 지도 |
| Start | Vita 메뉴 | 게임 메뉴 (일시정지 / 타이틀 복귀 / 화면비 / 치트) |
| 오른쪽 스틱 / R3 | `Q` | 원본 옵션 / 일시정지 |

### 단축키 및 환경 설정
- **`Select + L`**: 화면 비율 순환 (`4:3` → `16:9` → `zoom`)
- **`Select + R`**: 치트 메뉴 바로 열기 / 닫기
- **`ux0:data/re3/re3.env`**: `RE3_ASPECT=stretch|zoom`, `RE3_KEEP_INI=1`, `RE3_PADMAP=<VK 16진수 16개>`

---

## 소스에서 빌드하기 (WSL + VitaSDK)

이 저장소(`re3-recomp/`)는 상위 작업 폴더에 `deps/`와 `re3/`(사용자 소유의 원본 게임 파일)가 있다고 가정합니다.

```bash
# 상위 작업 폴더 기준
mkdir -p deps
git clone https://github.com/sp00nznet/pcrecomp.git deps/pcrecomp
git -C deps/pcrecomp checkout c15bbe6
git -C deps/pcrecomp apply ../../re3-recomp/patches/pcrecomp-vita-all.patch
git clone https://github.com/phoboslab/pl_mpeg.git deps/pl_mpeg

# 본인 소유 게임 실행 파일 리프트 (gen/ 은 git-ignored)
(cd re3-recomp && python3 tools/lift.py ../re3 ../deps/pcrecomp)

# 릴리스 VPK 빌드 (v1.0.0: RE3_VITA_ENABLE_LOG=0, APP_VER=01.00 기본값) → ../re3_vita.vpk
sed -i 's/\r$//' re3-recomp/vita/build_vita.sh
RE3_VITA_ENABLE_LOG=0 APP_VER=01.00 ./re3-recomp/vita/build_vita.sh

# (선택) 실기 프로파일링 로그 빌드 (perf/hot 포함)
RE3_VITA_ENABLE_LOG=1 ./re3-recomp/vita/build_vita.sh
```

---

## AI 에이전트용 포팅 템플릿 (`vita_pcrecomp_template/`)

이 포트에서 실기 검증된 게임 독립적 런타임(`vitaGL` DirectDraw/D3D6 프레젠터, VFP 나눗셈, Core 1 `pl_mpeg`/MS-ADPCM 워커, 4:3 터치→마우스 매핑, 빌드 템플릿)과 최적화 절차를 정리했습니다. 다른 Win32 PC 게임을 AI 코딩 에이전트와 함께 PS Vita로 이식할 때 [AGENT_PORTING_SPEC.md](vita_pcrecomp_template/AGENT_PORTING_SPEC.md)를 참고하세요.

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
