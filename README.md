# WhateverGreen – `igfxfbc` (FBC / Dynamic FBC 강제 활성화)

이 브랜치(`experimental`)는 boot-arg `igfxfbc`를 비롯한 Intel 내장 GPU의 실험용 옵션을 넣은 WhateverGreen입니다.
Intel 내장 GPU의 **FBC(Frame Buffer Compression)** 와 **동적 FBC(Dynamic FBC)** 를, 기존의 안전장치가 꺼 버리더라도 강제로 켜 둡니다.

> **실험용입니다.** stolen memory(DVMT)가 모자란 상태에서 강제하면 화면이 깨지거나 커널 패닉이 날 수 있습니다.
> 동적 FBC는 이전 테스트에서 패닉이 보고된 경로입니다. 실기기에서는 일부 기능만 확인했고, FBC 강제는 실기 확인 기록이 없습니다([확인 범위](#확인-범위)).

## 기본값 정리

> **`experimental` 브랜치의 기본값은 아래 설명과 다릅니다.** 아래 내용과 `Manual/` 문서의 "기본으로 켜짐"은 `Personal-(UHD-620)` 기준입니다. 이 브랜치에서는 [`kern_igfx_defaults.hpp`](WhateverGreen/kern_igfx_defaults.hpp)의 네 항목이 모두 꺼져 있어 다음은 직접 켜야 합니다.
>
> - [기본으로 켜져 있음](#기본으로-켜져-있음) 표의 FBC부터 효율 클럭, 동적 CDCLK까지: `igfxpwr`의 해당 비트 또는 `enable-*` 프로퍼티
> - 하이버네이트 디스플레이 사이클과 화면 넘겨받기: `-igfxs4cycle`, `-igfxs4handoff`
> - VBT 확인 없는 DRRS: `-igfxdrrs`와 함께 `-igfxdrrsforce`

이 브랜치에서 아무 boot-arg도 주지 않았을 때의 상태입니다. 코드와 문서를 읽고 정리한 것입니다. 실기에서 확인한 범위는 아래와 같습니다.

### 확인 범위

- Debug/Release 빌드를 했습니다.
- Kaby/Comet Lake 노트북(Debug 빌드)에서 파워 게이팅이 켜지는 것과 프레임버퍼가 SAGV를 직접 제어하는 것을 확인했습니다.
- PSR/eDP 보고는 PSR을 지원하지 않는 eDP 1.2 패널의 노트북에서 확인했습니다.
- PSR 켜기(`-igfxpsr`, `-igfxpsr2`)는 PSR을 지원하는 패널이 없어 **한 번도 동작시켜 보지 못했습니다**. Linux i915 소스를 보고 만들었고, 빌드와 계산 부분의 호스트 테스트만 했습니다.
- Comet Lake-U MacBookPro16,3에서 DC5/DC6 진입 횟수를 확인했습니다.
- DRRS는 MacBookPro16,3(60/48Hz 패널, Debug 빌드)에서 유휴 시 48Hz, 화면 갱신 시 60Hz, S3 복귀 뒤 재개를 확인했습니다. 해상도 변경과 장시간 사용은 확인하지 않았습니다.
- IPC, RC6 타이머, 링 클럭 표, RPS 기본값, TLB 몫, 효율 클럭은 Linux i915 소스를 보고 만든 것이고, 실제 Mac에서 확인하지 않았습니다.
- FBC 강제, 두 workaround 비트, 이후의 SAGV·깨우기 수정은 실기 확인 기록이 없습니다. 절전 효과는 측정하지 않았습니다.

### 기본으로 켜져 있음

| 기능 | 대상 | 끄는 방법 |
| --- | --- | --- |
| FBC (`igfxpwr=2`에 해당) | Kaby/Coffee/Comet Lake | `-igfxnofbc` 또는 `disable-fbc` |
| 파워 게이팅 (`1024`) | Kaby/Coffee/Comet Lake. Apple 드라이버가 RC6를 켠 경우에 한하고, Apple GuC 사용 시 동작하지 않음 | `-igfxnopg` 또는 `disable-power-gating` |
| SAGV (`8192`) | Kaby/Coffee/Comet Lake | `-igfxnosagv` 또는 `disable-sagv` |
| WaEnableChickenDCPR (`32768`): `0x46430` 비트 13이 꺼져 있으면 켬 | Kaby/Coffee/Comet Lake | `-igfxnodcprwa` 또는 `disable-chicken-dcpr-workaround` |
| WAC6entrylatency (`65536`): `0x9044` 비트 30이 꺼져 있으면 켬 | Kaby/Coffee/Comet Lake | `-igfxnorc6wa` 또는 `disable-rc6-entry-latency-workaround` |
| IPC (`131072`): 디스플레이 메모리 요청 우선순위 제어. 두 메모리 채널의 구성이 같을 때만 켬 | Kaby/Coffee/Comet Lake | `-igfxnoipc` 또는 `disable-ipc` |
| RC6 타이머 (`262144`): `0xA09C`, `0xA0A8`, `0xA0AC`, `0xA0B8`를 i915 값으로 | Kaby/Coffee/Comet Lake. Apple GuC 사용 시 동작하지 않음 | `-igfxnorc6cfg` 또는 `disable-rc6-timers` |
| 링 클럭 표 (`524288`): GPU 클럭마다 링 클럭을 2배로 pcode에 등록 | Kaby/Coffee/Comet Lake | `-igfxnoring` 또는 `disable-ring-frequency-table` |
| RPS 기본값 (`1048576`): 영상용 클럭 `0xA00C`=RP1, 유휴 대기 `0xA070`=10 | Kaby/Coffee/Comet Lake. Apple GuC 사용 시 동작하지 않음 | `-igfxnorpscfg` 또는 `disable-rps-defaults` |
| GPGPU용 TLB 몫 (`2097152`): `0x4DD4`=`0x67F1427F` | Kaby/Coffee/Comet Lake | `-igfxnotlb` 또는 `disable-gpgpu-tlb-workaround` |
| 효율 클럭 (`4194304`): `igfxrpsc=6`의 기준 클럭을 pcode에서 읽음 | `igfxrpsc=6`을 쓸 때만 | `-igfxnorpe`(예전처럼 300MHz) 또는 `disable-efficient-frequency` |
| 동적 CDCLK (`4`): 해상도와 Hz에 필요한 가장 낮은 디스플레이 클럭, 외장 디스플레이가 있으면 675MHz. **실기에서 확인하지 않음** | Kaby/Coffee/Comet Lake. Apple 펌웨어에서는 꺼짐 | `-igfxnocdclk` 또는 `disable-dynamic-cdclk` |
| 하이버네이트 화면 넘겨받기 (`-igfxs4handoff`): S4에서 깰 때 펌웨어가 켜 둔 화면을 먼저 끄고 한 번만 켬. Comet Lake 노트북 한 대(15.8.2)에서 동작 확인. KBL 프레임버퍼는 하드웨어 시험 안 함 | CFL 프레임버퍼 (KBL 프레임버퍼는 `-igfxs4handoff`를 넣어야 켜짐) | `-igfxnos4handoff` 또는 `disable-hibernate-display-handoff` (아래 사이클만 사용) |
| 하이버네이트 디스플레이 사이클 (`-igfxs4cycle`): 넘겨받기가 안 됐을 때 화면을 껐다 켬 | Skylake 이상 | `-igfxnos4fix` (넘겨받기도 함께 꺼짐) |
| DP→HDMI 커넥터 패치(디지털 오디오) | Sandy Bridge 이상, 프레임버퍼 패치를 직접 하지 않을 때 | `-igfxnohdmi` 또는 `disable-hdmi-patches` |
| 외부 디스플레이 complete modeset | Kaby Lake 이상 (Skylake는 `igfxfcms=1`을 줘야 함) | `igfxfcms`로 조정, `igfxpwr=128`로 끔 |
| ForceWake 타임아웃 우회 | Kaby/Coffee/Comet Lake | `-igfxnofwwa` 또는 `disable-force-wake-workaround` (Apple의 원래 방식 사용) |
| WhateverGreen 자체 | macOS 26까지 | `-wegoff` (그 이후 버전은 `-wegbeta`가 있어야 켜짐) |

- FBC부터 동적 CDCLK까지 앞의 열두 가지는 `igfxpwr` 값과 상관없이 켜지며, `igfxpwr=0`으로는 끌 수 없습니다.
- Release 빌드에서는 `weg-*` IORegistry 속성과 igfx 정보 로그가 나오지 않습니다(Debug 빌드에서만 나옴). 실패 로그는 남습니다.

### 기본으로 꺼져 있음 (직접 켜야 함)

device property는 IGPU 디바이스에 넣습니다. 켜고 끄는 항목(`enable-*`, `disable-*`, `report-*` 등 이름 property 전부)은 값이 0이면 꺼지고 0이 아닌 값이면 켜집니다. 값 없이 키만 있는 빈 Data는 켜짐으로 봅니다. Data는 길이와 상관없이 바이트 하나라도 0이 아니면 켜짐이므로 `<01>`이나 `<01000000>`을 쓰면 됩니다. 숫자를 받는 항목(`igfxpwr`, `igfxfbc`, `rps-control`, `gt-floor-freq`, `cdclk-freq`, `dpst-level`, `igfxfw`)은 길이가 정확히 4바이트인 Data(리틀 엔디언, 예: 2는 `<02000000>`)만 읽습니다. Number 타입은 읽지 못합니다. boot-arg와 property가 둘 다 있으면 boot-arg가 우선합니다.

| 옵션 | IGPU device property | 내용 |
| --- | --- | --- |
| `igfxfbc=1`, `igfxfbc=2` | `igfxfbc` (숫자 1 또는 2) | FBC / 동적 FBC를 안전장치와 무관하게 강제. 기본 FBC와 달리 안전장치가 걸려도 끄지 않음 |
| `-igfxdynfbc` | `enable-dynamic-fbc` | 동적 FBC 요청. DVMT 96MB의 Comet Lake 노트북 한 대에서 동작 확인. 이전 시험에서는 패닉이 난 적이 있음 |
| `-igfxfbctimerguard` | `enable-fbc-timer-guard` | FBC 타이머 보호. CFL 프레임버퍼 드라이버가 15.8.2 (24H232), 13.7.7 (22H722), 14.8.10 (23J643), 26.7.5 (25G450) 빌드와 정확히 같을 때만 동작. 15.8.2 외의 세 버전은 **부팅해 보지 않았습니다** |
| `-igfxpmlifecycle` | `enable-pm-lifecycle` | 전원 상태 추적과 FBC 검증. CFL 프레임버퍼 드라이버가 15.8.2 (24H232), 13.7.7 (22H722), 14.8.10 (23J643), 26.7.5 (25G450) 빌드와 정확히 같을 때만 동작. 15.8.2 외의 세 버전은 **부팅해 보지 않았습니다** |
| `-igfxdrrs` | `enable-drrs` | 내장 패널이 1초 동안 그대로면 EDID의 낮은 주사율(예: 60→48Hz)로 낮춤. 꺼져 있음([확인 범위](#확인-범위)). macOS 14.8.10 (23J643)에서는 드라이버에 인라인된 쓰기를 훅으로 되돌려 동작하게 했으며 **부팅해 보지 않았습니다** |
| `-igfxpsr` | `enable-psr` | PSR1을 지원하는 내장 eDP 패널에서 화면이 0.2초 동안 그대로면 패널이 스스로 화면을 유지하게 함. 꺼져 있음. **실기에서 확인하지 않음** ([PSR 켜기](#psr-켜기--igfxpsr)) |
| `-igfxpsr2` | `enable-psr2` | PSR2를 지원하는 패널에서는 PSR2(화면이 바뀌면 바뀐 줄만 보냄), 아니면 PSR1. 꺼져 있음. **실기에서 확인하지 않음** ([PSR2](#psr2--igfxpsr2)) |
| `-igfxdrrsbat` | `drrs-battery-only` | `-igfxdrrs`를 배터리에서만 사용. **실기에서 확인하지 않음** |
| `-igfxdither6` | `enable-dither-6bpc` | EDID상 색당 6비트인 내장 패널에서 디더링 목표를 8비트 대신 6비트로 함 (Linux i915처럼, Kaby/Coffee/Comet Lake). 실제 Mac에서 확인하지 않음. macOS 14.8.10 (23J643)에서는 드라이버에 인라인된 쓰기를 훅으로 되돌려 동작하게 했으며 **부팅해 보지 않았습니다** |
| `igfxcdclk=540`, `450`, `337` | `cdclk-freq` (숫자, MHz) | 디스플레이 클럭(CDCLK)을 동적 CDCLK 대신 이 값으로 고정 (Kaby/Coffee/Comet Lake). 화면이 한 번 꺼졌다 켜진 뒤부터 적용. 클럭이 감당하지 못하는 해상도는 목록에서 빠짐. `337`은 Comet Lake 노트북 한 대의 내장 화면(1920x1080, HiDPI 1280x720)에서만 확인. `Manual/IntelPowerExperiments.md`의 Display clock 항목 참고 |
| `igfxpwr=8` | `enable-epp-boost` | CPU의 HWP EPP를 부스트에 반영 |
| `igfxpwr=16`, `32`, `64` | `disable-psr`, `limit-dc5`, `disable-dc-states` | PSR 끔, DC 상태를 DC5로 제한, DC5/DC6 끔 |
| `igfxpwr=128` | `disable-forced-complete-modeset` | 강제 complete modeset 끔 |
| `igfxpwr=512`, `2048`, `4096` | `report-psr`, `report-sagv`, `report-edp-link` | PSR/eDP 보고, SAGV 쓰기 로그, eDP 링크 로그 (아무것도 바꾸지 않음) |
| `igfxpwr=16384` | `force-sagv-management` | 프레임버퍼가 SAGV 제어를 써도 계속 관리 |
| `igfxpwr=1`, `256` | `enable-power-diagnose`, `enable-dynamic-fbc-observation` | 관측/진단. Debug 빌드에서만 동작. `1`은 Debug 빌드에서 기본으로 켜지며 `-igfxnodiag` 또는 `disable-power-diagnose`로 끔 |
| `igfxrpsc=1`~`7` | `rps-control` (숫자) | RPS 제어(GPU 주파수 부스트/정책). `7`은 Linux처럼 GPU 인터럽트로 정하고, CPU가 GPU를 기다리거나 화면 전환이 늦으면 최대 클럭으로 올리며, 배터리에서도 최대 클럭을 씁니다(배터리를 아끼려면 `6`). CPU가 한계 온도에 가까우면 중간 클럭까지만 씁니다(노트북 한 대에서만 확인). `5`, `6`, `7`은 전원 상태가 필요합니다. 데스크톱 SMBIOS에서 배터리 정보가 없으면 외부 전원으로 보고, 노트북 SMBIOS에서 없으면(배터리 드라이버 없음) Apple 드라이버에 맡깁니다 |
| `-igfxnointeractive` | `disable-rps-interactive` | `igfxrpsc=6`에서 화면이 바뀌는 동안 GPU 클럭을 더 쉽게 올리는 동작을 끔 (Linux처럼 기본으로 켜져 있음) |
| `-igfxflipboost` | `enable-flip-boost` | `igfxrpsc=6`에서 애니메이션의 다음 프레임이 늦고 GPU가 바쁘면 잠깐 최고 클럭을 요청 (배터리·발열 상한 안에서). 꺼져 있음. **실기에서 확인하지 않음** |
| `igfxeu=4`, `6` | `eu-limit` (숫자) | 서브슬라이스당 EU를 8 대신 4나 6으로 요청 (Kaby/Coffee/Comet Lake, KBL 가속기). 전력 실험. 큰 Metal 컴퓨트 작업에서 GPU가 멈출 수 있음. 꺼져 있음. **실기에서 확인하지 않음** |
| `sysctl debug.weg_gt_min_mhz`, `weg_gt_max_mhz`, `weg_gt_act_mhz` | boot-arg 아님 (`igfxrpsc=6`, `7`일 때) | Linux의 `gt_min/max/act_freq_mhz`처럼 실행 중에 클럭 하한·상한(MHz, `0`은 없음, `sudo` 필요)을 정하고 실제 클럭을 읽음(`7`에서만). 상한은 대기·늦은 프레임 부스트도 막고, 하한은 온도·전원 상한을 넘지 않음. **실기에서 확인하지 않음** |
| `igfxgtfloor=MHz` | `gt-floor-freq` (MHz 숫자) | Apple GuC 사용 시 최소 GPU 주파수 하한 낮춤 |
| `igfxdpst=1`~`4` | `dpst-level` (숫자) | 화면 내용에 따라 백라이트를 낮추고 픽셀을 밝게 보정(DPST). `1`은 측정만, `2`~`4`는 최대 10, 20, 30%까지 낮춤. 내장 LCD만. **실기에서 확인하지 않음.** `Manual/IntelPowerExperiments.md`의 Content adaptive backlight 항목 참고. macOS 14.8.10 (23J643)에서는 드라이버에 인라인된 쓰기를 훅으로 되돌려 동작하게 했으며 **부팅해 보지 않았습니다** (`-igfxblt` 없이 사용) |
| `-igfxbls` | `enable-backlight-smoother` | 백라이트 부드럽게 |
| `-igfxblr` | `enable-backlight-registers-fix` | 백라이트 레지스터 수정. **macOS 15.8.2에서는 이 옵션을 쓰세요** (Comet Lake 노트북 한 대에서 확인) |
| `-igfxblt` | `enable-backlight-registers-alternative-fix` | 백라이트 대체 수정. 드라이버가 백라이트를 직접 쓰는 macOS(13.4~14)용. 15.8.2처럼 공용 함수로 쓰는 드라이버에서는 자동으로 `-igfxblr` 방식을 씀 (자동 전환은 실기에서 확인하지 않음) |
| `-igfxmlr` | `enable-dpcd-max-link-rate-fix` | DPCD 최대 링크 속도 수정 |
| `-igfxmpc` | `enable-max-pixel-clock-override`, `max-pixel-clock-frequency` | 최대 픽셀 클럭 상향 |
| `-igfxdvmt` | `enable-dvmt-calc-fix` | DVMT 계산 수정 (Ice Lake) |
| `-igfxcdc` | `enable-cdclk-frequency-fix` | CDCLK 주파수 수정 (Ice Lake) |
| `-igfxdbeo` | `enable-dbuf-early-optimizer` | DBUF 수정 (Ice Lake 이상) |
| `-igfxhdmidivs` | `enable-hdmi-dividers-fix` | 고픽셀클럭 HDMI 연결 루프 수정 |
| `-igfxlspcon` | `enable-lspcon-support` | LSPCON 지원 |
| `igfxfw=1` | `igfxfw` (숫자 1) | Intel 범용 GuC 펌웨어가 GPU 작업을 배분 (macOS 15.8.2). 13.7.7 (22H722), 14.8.10 (23J643), 26.7.5 (25G450)에서도 켜지지만 드라이버 분석으로만 확인했고 **그 버전들에서는 부팅해 보지 않았습니다**(멈춤이나 커널 패닉이 날 수 있음). 이 셋은 가속기 드라이버가 정확히 그 빌드가 아니면 원래 스케줄러를 씁니다. 실험용이고 노트북 한 대에서만 확인. 속도나 배터리 이득은 측정되지 않음. |
| `igfxfw=3` | `igfxfw` (숫자 3) | **실험용, 이득 없음.** `igfxfw=1`과 같되 GuC 9.39 대신 GuC 70.1.1로 Apple의 `IGScheduler4`가 모든 작업을 제출합니다. 완료 순서를 지키려고 다른 context의 앞 작업이 끝난 뒤에 제출하므로 엔진마다 한 번에 context 하나만 돕니다. 2초 넘게 걸리면 CPU의 대기 목록에 두었다가 끝난 뒤에 제출합니다. GPU가 멈추면 i915처럼 멈춘 context의 선점 시간을 1us로 줄여 GuC가 그 엔진만 리셋하게 하고, 안 되면 GPU 전체를 리셋합니다. 잠자기 전에는 GuC에 client soft reset을 보냅니다. 시분할과 선점 제한 시간은 끕니다. Comet Lake 노트북 한 대에서 부팅, Metal 시험, H.264/HEVC 인코딩·디코딩, 잠자기/깨우기, 멈춤 복구를 짧게 확인했습니다. hibernate, 장시간 사용, 전력은 확인하지 않았습니다. **부팅이 안 되거나 화면이 멈출 수 있습니다** macOS 15.8.2의 KBL 가속기만, Skylake 제외. 다른 곳에서는 `igfxfw=1`처럼 GuC 9.39를 씁니다. **기본은 꺼짐.** |
| `-igfxhuc` | `enable-huc` | `igfxfw=1`과 함께 쓰면 Intel HuC 2.0.1810 펌웨어(linux-firmware, kext에 포함)를 GuC보다 먼저 올리고 GuC로 인증합니다. macOS 15.8.2의 KBL 가속기만, Skylake 제외. Apple 미디어 드라이버는 Apple의 HuC에 맞춰져 있어, 인증돼도 인코딩 중 화면 깨짐이나 멈춤이 생길 수 있습니다. **기본은 꺼짐.** Comet Lake 노트북 한 대에서 부팅했고 잠자기에서 깬 뒤 인증되는 것을 확인했습니다. H.264 인코딩 비트레이트는 켜기 전과 같아 확인된 이득은 없습니다. hibernate, GPU 멈춤 복구, 영상 재생은 시험하지 않았습니다. 인증에 실패하면 로그만 남기고 GuC는 그대로 씁니다. 결과는 `sudo dmesg \| grep HuC` |
| `-igfxguc70` | `enable-guc70` (`-igfxguc70run`은 boot-arg만) | **실험용, 이득 없음.** `igfxfw=0`(PC의 기본)일 때 GuC 70.1.1과 HuC 4.0.0(kext에 포함)을 올리고 HuC를 인증합니다. 작업 배분은 Apple의 CPU 스케줄러가 계속 합니다. `-igfxguc70run`을 함께 주면 부팅 때 한 번, 비어 있는 VEBOX에 context 하나를 GuC로 실행해 보고 엔진을 Apple에 돌려줍니다. macOS 15.8.2의 KBL 가속기만, Skylake 제외. **기본은 꺼짐.** Comet Lake 노트북 한 대에서 로드, 인증, 실행, 영상 재생, 잠자기/깨우기를 확인했습니다. 렌더 엔진, 여러 작업, 멈춤 복구, hibernate는 시험하지 않았고, 절전에서 깬 뒤에는 GuC를 다시 올리지 않습니다. 결과는 `ioreg -l \| grep weg-guc70` |
| `igfxfw=2` | `igfxfw` (숫자 2) | Apple GuC 펌웨어 강제 로드 |
| `-igfxdmc` | `enable-dmc-load` (값이 0이 아니면 켬), 파일 경로는 `dmc-firmware-path`(문자열) | **꺼져 있습니다.** DMC 펌웨어(DC5/DC6를 실행하는 칩 내부 펌웨어)가 없을 때 파일에서 올립니다. `Manual/IntelPowerExperiments.md`의 DMC firmware 항목 참고 |
| `dc6config=0`~`3` (Apple의 boot-arg) | `dc6config` (4바이트 Data, 예: `<00000000>`) | Apple 프레임버퍼가 읽는 DC6 설정. 기본값이 3이라 `3`을 주면 달라지는 것이 없습니다. boot-arg가 있으면 boot-arg가 우선하고, 3보다 큰 값은 Apple 코드가 3으로 바꿉니다. 값별 동작은 `Manual/IntelPowerExperiments.md`의 dc6config 항목에 있습니다(macOS 15.8.2의 KBL 프레임버퍼를 읽어 추정한 것). |

`igfxpwr` 숫자 property(비트마스크)도 계속 쓸 수 있고, 위의 이름 property와 합쳐집니다. 이름 property는 값이 0이 아니면 켜지고 0이면 꺼집니다. `disable-psr`, `disable-dc-states`, `disable-forced-complete-modeset`은 PSR, DC 상태, 강제 complete modeset을 끄는 옵션이고, FBC, 파워 게이팅, SAGV와 두 workaround 비트를 끄는 것은 `disable-fbc`, `disable-power-gating`, `disable-sagv`, `disable-chicken-dcpr-workaround`, `disable-rc6-entry-latency-workaround`입니다. 이 브랜치에서 새로 추가한 property는 `igfxpwr` 비트별 이름, `enable-dynamic-fbc`, `enable-fbc-timer-guard`, `enable-pm-lifecycle`, `igfxfbc`, `igfxpwr`이고, 나머지는 experimental README의 기존 이름입니다.

DC 상태와 RC6는 이 브랜치에서 켤 수 없고 Apple 드라이버가 요청한 것을 낮추거나 보고만 하므로 기본값에 포함되지 않습니다. PSR은 `-igfxpsr`, `-igfxpsr2`로 켤 수 있지만 실기에서 확인하지 않아 기본값에 넣지 않았습니다.

## boot-arg

값을 직접 계산하지 않아도 됩니다. 아래 스크립트가 쓰고 싶은 기능을 물어보고, 넣을 boot-arg와 DeviceProperties 값을 알려 줍니다(영어). 화면에 출력만 하고 시스템은 바꾸지 않습니다.

내려받지 않고 바로 실행합니다. 하나씩 물어봅니다.

```bash
bash -c "$(curl -fsSL https://raw.githubusercontent.com/amane1234/WhateverGreen/master/Tools/weg-options.sh)"
```

지금 쓰는 boot-args의 뜻을 설명합니다.

```bash
bash -c "$(curl -fsSL https://raw.githubusercontent.com/amane1234/WhateverGreen/master/Tools/weg-options.sh)" weg-options -e
```

저장소를 받아 두었다면:

```bash
./Tools/weg-options.sh       # 하나씩 물어봄
./Tools/weg-options.sh -e    # 지금 쓰는 boot-args 설명
./Tools/weg-options.sh -h    # 도움말
```

| boot-arg | 동작 |
| --- | --- |
| `igfxfbc=1` | FBC를 강제합니다. |
| `igfxfbc=2` | FBC와 동적 FBC를 모두 강제합니다. |

- 지원 세대: Kaby Lake, Coffee Lake, Comet Lake (그 외에서는 무시됩니다).
- 그 외의 값(`0` 제외)은 로그를 남기고 무시합니다.
- `igfxpwr=2`(FBC 요청)를 함께 줄 필요는 없습니다. `igfxfbc`가 이를 포함합니다.
- 동적 FBC는 `-igfxfbctimerguard`(FBC 타이머 보호)와 같이 쓰는 것을 권장합니다.

### 절전 실험 옵션 (`igfxpwr`)

| boot-arg | 동작 |
| --- | --- |
| `igfxpwr=512` | PSR 보고: Apple 프레임버퍼가 PSR1/PSR2 enable 비트를 쓰는지 시스템 로그에 남깁니다. 아무것도 바꾸지 않습니다. 쓰지 않는다면 Apple 드라이버가 이 패널의 PSR을 켜지 않는다는 뜻입니다. 패널이 지원하면 [`-igfxpsr`](#psr-켜기--igfxpsr)이나 [`-igfxpsr2`](#psr2--igfxpsr2)로 켜 볼 수 있습니다. |
| `igfxpwr=8192` | **기본으로 켜져 있습니다.** SAGV(시스템 에이전트 전압/주파수 조절)를 Linux i915처럼 pcode 메일박스로 켭니다. 활성 파이프가 1개 이하이고 인터레이스가 아닐 때 켜고, 그렇지 않으면 끕니다. Linux처럼 워터마크 검사도 합니다. Apple 드라이버가 켠 워터마크 레벨 중 모든 플레인이 공통으로 켠 가장 높은 레벨의 메모리 지연(pcode)이 30 µs 이상일 때만 켜고, 아니거나 읽을 수 없으면 켜지 않습니다. Apple의 워터마크는 i915의 것과 다르므로 화면 언더런이나 깜빡임이 생길 수 있습니다. `-igfxnosagv`로 끌 수 있습니다. 프레임버퍼가 파이프를 켜기 직전에 SAGV를 먼저 끄고, 1초 뒤부터 조건이 맞으면 다시 켭니다. 잠자기에서 깨어나면 다시 설정합니다. 프레임버퍼가 SAGV 제어를 직접 쓰거나 pcode에 SAGV 명령이 없으면 손대지 않습니다. 로그는 `SAGV:`로 시작합니다. |
| `igfxpwr=1024` | **기본으로 켜져 있습니다**(`-igfxnopg`로 끔). Apple 드라이버가 RC6를 켠 경우에 한해 render/media 파워 게이팅(`GEN9_PG_ENABLE` 0xA210, 유휴 히스테리시스 250)을 켭니다. Linux i915처럼 GT 등급과 무관하게 적용합니다. Apple GuC 사용 시에는 동작하지 않습니다. 결과는 시스템 로그(`igfx_pm`)의 `power gating:` 줄에 남습니다. |

### PSR 켜기 (`-igfxpsr`)

PSR(Panel Self Refresh)은 화면이 그대로인 동안 패널이 자기 메모리의 화면을 보여 주고 iGPU는 전송을 멈추는 기능입니다. macOS 15.8.2의 CFL 프레임버퍼를 읽어 보면 PSR을 켜는 코드는 Mac 전용 TCON에만 있어서, 일반 노트북 패널은 WhateverGreen이 직접 켭니다.

**PSR을 지원하는 패널로 동작시켜 본 적이 없습니다. 화면이 멈추거나 깜빡이거나 검게 될 수 있으니, 이 옵션이 없는 EFI를 USB에 두고 처음에는 시험용 USB EFI에서만 켜세요.**

- 대상: Kaby/Coffee/Comet Lake, KBL·CFL 프레임버퍼, 내장 eDP 패널. Mac 펌웨어에서는 켜지 않습니다.
- `-igfxpsr`은 PSR1만 씁니다. PSR2 패널도 PSR1로 동작시킵니다. PSR2는 [별도 옵션](#psr2--igfxpsr2)입니다.
- 화면 전환, 커서 이동, 밝기(DPST) 조정, 감마 변경이 0.2초 동안 없으면 들어가고, 하나라도 있으면 나옵니다.
- DC5/DC6가 켜져 있는 동안에는 들어가지 않습니다.
- Apple 드라이버가 패널의 AUX 채널을 읽기 전에 나옵니다.
- `-igfxdrrs`와 함께 주면 PSR만 쓰고, 패널이 PSR을 지원하지 않거나 PSR 오류가 나면 DRRS를 씁니다.
- 패널 오류, AUX 실패, self refresh가 제때 끝나지 않는 일이 생기면 다음 부팅까지 끕니다.
- `igfxpwr=16`(`disable-psr`)이 있으면 켜지 않습니다.

시험 순서:

1. `igfxpwr=512`로 부팅해 패널이 PSR을 지원하는지 봅니다. `sudo dmesg | grep "PSR: panel"`의 `DPCD 0x70` 값이 0이면 지원하지 않습니다(Debug 빌드는 IGPU의 `weg-psr-panel`에도 남깁니다).
2. `-igfxpsr`을 넣고 부팅한 뒤, 잠시 화면을 그대로 두었다가 `ioreg -l -x | grep weg-psr`를 봅니다(Release 빌드에도 나옵니다).
   - `weg-psr-status`: `on:`은 켜는 중, `waiting:`은 지금은 못 들어가는 이유, `off:`는 이번 부팅에서 쓰지 않는 이유입니다.
   - `weg-psr-entries`: WhateverGreen이 PSR을 켠 횟수입니다.
   - `weg-psr-srd-status`: 마지막으로 PSR에서 나올 때의 `SRD_STATUS`입니다. 상위 3비트가 0이 아니면 그때 하드웨어가 실제로 self refresh 중이었습니다. `weg-psr-perf-count`는 하드웨어의 PSR 성능 카운터입니다.
3. 화면이 늦게 갱신되거나 멈추거나 깜빡이면 `-igfxpsr`을 뺍니다. 잠자기/깨우기, 덮개 닫기, 외부 모니터 연결도 확인하세요.

결과(패널, macOS 버전, 위 `ioreg` 출력)를 알려 주시면 도움이 됩니다.

#### PSR2 (`-igfxpsr2`)

PSR1은 화면이 바뀌면 빠져나오지만, PSR2는 켜 둔 채 하드웨어가 바뀐 줄만 패널에 보냅니다. `-igfxpsr2`(또는 IGPU 프로퍼티 `enable-psr2`)만 주면 되고, 기본은 꺼짐입니다.

**PSR2 패널에서 한 번도 실행해 보지 않았습니다.** 화면 일부가 늦게 바뀌거나 남아 있거나 깜빡일 수 있고, GPU를 거치지 않고 화면 메모리에 직접 그리는 내용(패닉 화면 등)은 보이지 않을 수 있습니다. 처음에는 시험용 USB EFI에서만 켜세요. 문제가 있으면 `-igfxpsr2`를 빼고 `-igfxpsr`(PSR1)로 비교하세요.

- PSR2를 쓰는 조건(하나라도 아니면 PSR1): 패널이 Y 좌표와 ALPM이 있는 PSR2를 지원, 3640x2304 이하, 채널당 8비트 이하, 파이프 A, 패널의 갱신 단위와 화면의 blanking이 맞음.
- 페이지 플립과 커서 이동에는 나오지 않습니다. Apple 드라이버가 VBL 인터럽트를 켜 둔 동안에는 하드웨어가 PSR2를 멈추므로, 실제로 얼마나 켜져 있는지는 알 수 없습니다.
- vblank 대기, 감마, 밝기(DPST), 디스플레이 클럭, 해상도, 전원 상태 변경, DC5/DC6 켜기, AUX 읽기 전에는 나오고, 0.2초 동안 화면이 그대로면 다시 들어갑니다.
- 60초마다 잠깐 나와 패널의 오류를 확인합니다. 그 뒤에는 화면이 0.2초 동안 그대로일 때 다시 들어갑니다.
- 패널 오류, ALPM 잠금 오류, AUX 실패, 제때 끝나지 않는 self refresh가 있으면 PSR1로도 돌아가지 않고 다음 부팅까지 끕니다.

`ioreg -l -x | grep weg-psr`의 값(위의 것에 더해):

- `weg-psr-status`: `on: PSR1`인지 `on: PSR2`인지 나옵니다.
- `weg-psr2-status`: PSR2를 쓰지 않는 이유, 또는 마지막으로 나올 때의 `PSR2_STATUS`입니다. 상위 4비트가 0이 아니면 하드웨어가 PSR2 상태였습니다.
- `weg-psr2-su`: `PSR2_SU_STATUS`(부분 갱신한 단위 수)입니다.
- `weg-psr2-event`: 하드웨어가 self refresh에서 나온 이유(`PSR_EVENT`)입니다.

### 추가된 Linux 기본값

모두 기본으로 켜져 있습니다. 결과는 시스템 로그(`igfx_pm`)에 남고, 잠자기에서 깨어나거나 GPU가 리셋되면 다시 적용합니다. 문제가 생기면 위 표의 boot-arg로 하나씩 꺼서 원인을 찾을 수 있습니다.

- **IPC** (`IPC:`): Linux처럼 메모리 두 채널의 구성이 같을 때만 켭니다. 램이 한 장이거나 두 장의 구성이 다르면 꺼 둡니다. IPC를 쓰려면 워터마크가 메모리 지연 4µs를 더 견뎌야 하므로, Apple 드라이버가 pcode에서 읽는 메모리 지연값에 4µs를 더해 줍니다. Apple 드라이버가 그 값을 읽고 켜져 있는 화면의 워터마크를 새로 쓴 것을 확인하기 전에는 IPC를 켜지 않습니다. `waiting:`이 계속 나오면 이 Mac에서는 그 과정을 볼 수 없어서 꺼진 채로 둔 것입니다. 화면이 깜빡이면 `-igfxnoipc`로 끄세요.
- **RC6 타이머** (`RC6 timers:`): Apple 드라이버가 RC6를 켰을 때만 씁니다. 진입 기준(`0xA0B8`)은 평가 주기 방식일 때만 바꿉니다. Apple 드라이버가 타임아웃 방식을 쓰면 같은 숫자의 뜻이 달라져 RC6에 늦게 들어가므로 Apple 값을 그대로 둡니다.
- **링 클럭 표** (`ring frequency table:`): 성능에는 도움이 될 수 있지만 부하가 있을 때 전력을 더 쓸 수 있습니다.
- **RPS 기본값** (`RPS defaults:`)과 **TLB 몫** (`GPGPU TLB share:`)은 값이 다를 때만 씁니다.
- **효율 클럭** (`efficient frequency:`): `igfxrpsc=6`을 켰을 때만 씁니다. pcode가 답하지 않으면 Linux처럼 RP1을 씁니다.

전력 측정 방법은 [Manual/MeasuringPower.md](Manual/MeasuringPower.md)를 참고하세요.

Linux i915의 기본값에 맞춰 FBC, 파워 게이팅, SAGV, 두 workaround 비트(`32768`, `65536`)와 [추가된 Linux 기본값](#추가된-linux-기본값)은 `igfxpwr`와 상관없이 항상 켜집니다(Kaby/Coffee/Comet Lake). 끄는 boot-arg는 각각 `-igfxnofbc`, `-igfxnopg`, `-igfxnosagv`, `-igfxnodcprwa`, `-igfxnorc6wa`이고(추가된 것은 [위의 표](#기본으로-켜져-있음)), IGPU 프로퍼티 `disable-fbc`, `disable-power-gating`, `disable-sagv`, `disable-chicken-dcpr-workaround`, `disable-rc6-entry-latency-workaround`(값이 0이 아니면 끔, 0이면 그대로 켜 둠)로도 끌 수 있습니다. `igfxfbc`도 같은 이름의 IGPU 프로퍼티(4바이트 Data)로 줄 수 있고 boot-arg가 우선합니다. `igfxpwr`는 boot-arg 대신 IGPU의 `igfxpwr` 프로퍼티(4바이트 Data, 예: `igfxpwr` = `<02000000>`은 `igfxpwr=2`)로도 줄 수 있고, 둘 다 있으면 boot-arg가 우선합니다. `igfxpwr`는 실험 옵션만 추가하므로 `igfxpwr=0`으로는 더 이상 끌 수 없습니다. 끄는 boot-arg는 `igfxpwr`와 `igfxfbc`보다 우선하며, `-igfxnofbc`가 있으면 `igfxfbc`는 무시됩니다. DC 상태와 RC6는 Apple 드라이버가 요청한 것보다 낮추거나 보고만 할 수 있어서 기본값에 넣지 않았습니다. PSR은 `-igfxpsr`로 켤 수 있지만 실기에서 확인하지 않아 기본값이 아닙니다. 실기에서 확인한 범위는 [확인 범위](#확인-범위)를 참고하세요. `igfxpwr=1024`는 RC6 자체를 켜지는 않습니다.

예:

```
igfxfbc=1
igfxfbc=2 -igfxfbctimerguard
```

## 무엇이 강제되는가

기존에는 `igfxpwr=2`와 `-igfxdynfbc`로 FBC를 요청해도 여러 안전장치가 FBC를 다시 끌 수 있었습니다.
`igfxfbc`는 아래 안전장치가 FBC를 끄지 못하게 합니다. 검사는 계속 실행되고, 걸린 이유는 시스템 로그에 한 번씩만 남습니다
(`igfxfbc keeps FBC on although: ...`).

| 항목 | 기존 동작 | `igfxfbc` 사용 시 |
| --- | --- | --- |
| 플랫폼 플래그 | `framebuffer-flags`를 직접 패치하면 FBC 요청을 건너뜀 | FBC(`0x4`)를 설정함. `igfxfbc=2`는 동적 FBC(`0x10`)도 설정함 |
| 압축 버퍼 | 예산 검사를 통과할 때만 예약 | 버퍼가 비어 있으면 예산이 모자라도 예약을 시도함 |
| DVMT·예약 예산 검사 | 모자라면 FBC 플래그를 지움 | 플래그를 지우지 않고 로그만 남김 |
| 동적 FBC 선행 조건 | lifecycle 훅, 내장 포트(connector 0), 포트·파이프·메모리 개수 검사에 실패하면 `0x10`을 지움 | 지우지 않음. `weg-dynamic-fbc-result`가 `forced by igfxfbc=2`로 표시됨 |
| FBC 감독(veto) | 검사에 실패하면 Apple의 FBC 켜기를 막고, 켜진 FBC를 끔 | 막지도 끄지도 않고 이유만 기록함 |

## 사용 전에

1. DVMT Pre-Allocated 값을 가능한 한 크게 잡으세요. 예산이 모자란 채로 강제하는 것이 가장 큰 위험입니다.

   stolen memory가 57MB인 프레임버퍼(`0x3E9B0000` 등)에서 FBC와 동적 FBC에 필요한 DVMT입니다. Apple 드라이버의 검사를 계산한 값이고, `framebuffer-stolenmem`이나 `framebuffer-fbmem`을 바꾸면 달라집니다. 부팅 때의 메모리 검사에서 모자라면 FBC는 자동으로 꺼집니다(`igfxfbc`로 강제한 경우는 제외).

   | HiDPI 설정 | 실제 렌더링 | 압축 버퍼 | 필요량 | DVMT |
   | --- | --- | --- | --- | --- |
   | 960×540 | 1920×1080 | 9MB | 75MB | 96MB |
   | 960×600 | 1920×1200 | 9MB | 75MB | 96MB |
   | 1280×720 | 2560×1440 | 15MB | 81MB | 96MB |
   | 1280×800 | 2560×1600 | 16MB | 82MB | 96MB |
   | 1440×900 | 2880×1800 | 21MB | 87MB | 96MB |
   | 1600×900 | 3200×1800 | 22MB | 88MB | 96MB |
   | 1680×1050 | 3360×2100 | 28MB | 94MB | 96MB |
   | 1920×1080 | 3840×2160 | 32MB | 98MB | 128MB |
   | 1920×1200 | 3840×2400 | 36MB | 102MB | 128MB |
   | 2048×1280 | 4096×2560 | 40MB | 106MB | 128MB |

   필요량은 `stolen + 압축 버퍼 + 9MB + 4KB`이고 DVMT보다 작아야 합니다. 압축 버퍼는 `가로 × 4바이트(512바이트 정렬) × 세로(최대 2560줄)`을 MB 단위로 올린 값이며 최소 9MB입니다. HiDPI가 아니면 실제 렌더링 열을 보세요. 동적 FBC는 FBC와 같은 버퍼를 쓰므로 DVMT가 더 들지 않습니다. 가로나 세로가 4096을 넘는 화면은 DVMT와 상관없이 FBC를 쓸 수 없습니다.

   부팅 때의 메모리 검사는 부트 콘솔 해상도만 봅니다. HiDPI 화면에 버퍼가 모자란 경우는 `-igfxpmlifecycle`을 켰을 때만 찾아서 FBC를 끕니다. `framebuffer-fbmem`을 직접 지정하면 그 크기가 그대로 쓰이므로 표의 압축 버퍼 이상이어야 합니다. 실제로 잡힌 크기는 IORegistry의 `weg-fbc-buffer-mb`에 나옵니다.

   **BIOS에서 DVMT를 바꿀 수 없을 때**

   DVMT는 BIOS가 부팅 초기에 예약하므로 OpenCore나 WhateverGreen으로 늘릴 수 없습니다. `-igfxdvmt`도 늘리는 옵션이 아니라 Ice Lake의 계산 오류를 고치는 패치입니다. 대신 `framebuffer-stolenmem`으로 드라이버가 프레임버퍼용으로 잡는 크기를 줄이면 필요한 DVMT가 작아집니다. BIOS에서 바꿀 수 없는 노트북은 32MB나 64MB인 경우가 많습니다.

   stolenmem별로 필요한 DVMT (`framebuffer-fbmem` 0, 실제 렌더링 기준):

   | stolenmem | 1920×1080 | 2560×1440 | 3200×1800 | 3840×2160 |
   | --- | --- | --- | --- | --- |
   | 57MB (`0x3E9B0000`, `0x3EA50009` 기본) | 96MB | 96MB | 96MB | 128MB |
   | 38MB | 64MB | 64MB | 96MB | 96MB |
   | 34MB (`0x59160000`, `0x87C00000` 기본) | 64MB | 64MB | 96MB | 96MB |

   DVMT가 64MB인 노트북에서 1920×1080을 1:1로 쓰는 예입니다. 필요량이 75MB에서 56MB로 줄어듭니다. IGPU(`PciRoot(0x0)/Pci(0x2,0x0)`)에 Data로 넣습니다.

   ```
   framebuffer-patch-enable = 01000000
   framebuffer-stolenmem    = 00006002   (38MB)
   ```

   boot-arg는 `igfxpwr=2 -igfxdynfbc -igfxfbctimerguard`입니다.

   - `framebuffer-fbmem`은 넣지 마세요. 그래야 버퍼가 자동으로 커집니다(이 예에서는 16MB).
   - `0x591B0000`은 fbmem이 기본 21MB라 64MB를 넘습니다. stolenmem 대신 `framebuffer-fbmem` = `00009000`(9MB)을 넣으면 56MB가 됩니다.
   - 1920×1080 HiDPI는 3840×2160을 렌더링하므로 stolenmem 38MB에서도 DVMT 96MB가 필요합니다. 19MB로 낮추면 계산상 64MB에 들어가지만, 그 해상도의 화면 한 장(약 32MB)보다 작아서 권하지 않습니다.
   - DVMT 32MB에서는 stolenmem이 19MB여도 37MB가 필요해서 FBC를 쓸 수 없습니다.
   - 계산한 값이며 stolenmem을 줄인 구성은 **실기에서 확인하지 않았습니다.** 복구용 OpenCore USB를 준비하고, 외장 모니터와 잠자기 복귀도 확인하세요.
   - 적용 후 IORegistry에서 `weg-fbc-dvmt-mb`(실제 DVMT), `weg-fbc-platform-budget-ok`(`1`이면 검사 통과), `weg-dynamic-fbc-result`(`requested`는 요청했다는 뜻이며 동작을 보장하지 않음)를 확인하세요.

2. 먼저 `igfxfbc=1`로 확인하고, 문제가 없을 때 `igfxfbc=2`로 올리세요.
3. 문제가 생기면 boot-arg를 지우면 기존(안전장치가 켜진) 동작으로 돌아갑니다.
4. 강제된 경우에는 시스템 로그에서 `igfx`로 검색하면 어떤 검사가 무시되었는지 볼 수 있습니다. IORegistry의 `weg-fbc-validation`에도 `forced on by igfxfbc although: …`로 남습니다.
5. `igfxfbc`는 Kaby/Coffee/Comet Lake에서만 동작하며, 그 밖의 환경에서는 무시했다는 로그만 남습니다. `-igfxpmlifecycle`과 함께 쓰면 동적 FBC 타이머 가드도 메모리 예산 때문에 막지 않습니다.

## 소스 위치

| 파일 | 내용 |
| --- | --- |
| `WhateverGreen/kern_igfx.cpp` | boot-arg 파싱(`processKernel`), 플랫폼 플래그 처리(`applyPowerFlags`), 감독 veto 우회(`wrapWriteFBCControl`, `refreshFBC`), 로그(`noteForcedFBC`) |
| `WhateverGreen/kern_igfx.hpp` | `forceFBC`, `forceDynamicFBC`, `noteForcedFBC` 선언 |
| `WhateverGreen/kern_igfx_defaults.hpp` | **이 브랜치에서 기본으로 켜는 것.** |
| `WhateverGreen/kern_igfx_pm.cpp` | 전원 관리의 중심: 후킹과 순서, 이벤트, RC6 감시 |
| `WhateverGreen/kern_igfx_rps.cpp`, `kern_igfx_rpsirq.cpp` | GPU 부하 측정과 정책(`igfxrpsc=3`~`6`), 인터럽트 방식(`igfxrpsc=7`) |
| `WhateverGreen/kern_igfx_gtpower.cpp`, `kern_igfx_pcode.cpp`, `kern_igfx_dmc.cpp` | 파워 게이팅과 GT 레지스터, SAGV·IPC·링 표, DMC 펌웨어 로드 |
| `WhateverGreen/kern_igfx_panel.cpp`, `kern_igfx_displaypolicy.cpp`, `kern_igfx_hibernate.cpp` | DRRS·PSR과 디더링, PSR·DC·eDP 링크, 하이버네이트 뒤 화면 |
| `WhateverGreen/kern_igfx_guc.cpp`, `kern_igfx_forcewake.cpp`, `kern_igfx_telemetry.cpp` | `igfxfw=1`, ForceWake, Debug 빌드의 `weg-*` 값 |
| `Manual/IntelPowerExperiments.md` | 기존 `igfxpwr` 등 전원 실험 옵션과 FBC 관련 상세 설명 |
| `Changelog.md` | 변경 내역 |

## 빌드

Xcode로 `WhateverGreen.xcodeproj`를 빌드합니다. 로그와 `weg-*` IORegistry 속성은 Debug 빌드에서만 나옵니다.

## 라이선스

원본 WhateverGreen의 라이선스를 따릅니다. `LICENSE.txt`를 참고하세요.

kext에 들어 있는 Intel GuC와 HuC 펌웨어는 Intel의 라이선스를 따릅니다. `Manual/LICENSE.i915`를 참고하세요.
