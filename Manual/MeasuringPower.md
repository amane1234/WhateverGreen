# 전력 측정 방법 (igfxfbc / igfxpwr 실험용)

이 문서는 `igfxfbc`, `igfxpwr=512`, `igfxpwr=1024` 같은 절전 실험이 실제로 전력을 줄였는지 확인하는 방법을 정리한 것입니다. 이 브랜치는 일부 기능만 실기에서 확인했고 절전 효과는 측정하지 않았으므로, 효과가 있다고 가정하지 말고 아래 방법으로 직접 확인하세요.

> 아래 명령과 키 이름은 일반적인 macOS 동작에 근거한 것입니다. 해킹토시에서는 SMC, 배터리 드라이버, 센서 kext 구성에 따라 값이 없거나 틀릴 수 있습니다. 값이 이상하면 외부 전력계로 교차 확인하세요.

## 1. 먼저 옵션이 실제로 적용되었는지 확인

전력을 재기 전에 옵션이 적용되었는지부터 봅니다. 적용되지 않았다면 비교가 의미 없습니다.

| 옵션 | 확인 방법 | 기대하는 결과 |
| --- | --- | --- |
| `igfxfbc=1/2` | `log show --last boot --predicate 'eventMessage CONTAINS "igfx"'` | `igfxfbc=… forces …` 줄. 검사에 걸린 이유는 `igfxfbc keeps FBC on although: …`로 한 번씩 나옵니다. |
| `igfxpwr=2` 계열 | Debug 빌드: `ioreg -l \| grep weg-fbc` | `weg-fbc-validation`, `weg-fbc-buffer-mb`, `weg-dynamic-fbc-result` |
| `igfxpwr=512` | 위와 같은 로그 명령 | `the framebuffer enables PSR1` 또는 `PSR2` 줄이 있으면 Apple이 PSR을 켜는 것입니다. 부팅 후 충분히 지나도 없으면 PSR이 꺼져 있다고 봅니다. |
| `igfxpwr=1024` | 같은 로그 명령, `igfx_pm` 검색 | `power gating: enabled by WhateverGreen`. `already enabled by Apple's driver`이면 추가 효과가 없고, `skipped`나 `not requested`이면 적용되지 않은 것입니다. |

Release 빌드는 `weg-*` IORegistry 속성을 게시하지 않으므로 시스템 로그만 사용할 수 있습니다. 속성까지 보려면 Debug 빌드가 필요합니다.

## 2. 측정 조건 통일

차이가 수십~수백 mW 수준이면 조건이 조금만 달라도 묻힙니다. 다음을 고정하세요.

- 같은 화면 밝기(수동 고정, 자동 밝기 끄기), 같은 해상도와 주사율.
- 어댑터를 뽑고 배터리로 측정합니다. 충전 중에는 충전 전력이 섞입니다.
- Wi‑Fi, Bluetooth, 키보드 백라이트, 외부 장치 상태를 같게 합니다.
- Spotlight 색인, Time Machine, 업데이트 같은 백그라운드 작업이 끝난 뒤에 시작합니다. `top -o cpu`로 CPU가 조용한지 봅니다.
- 부팅 후 5분 정도 두고 시작합니다.
- 각 설정을 번갈아 최소 3번 측정하고 평균과 편차를 봅니다. A, B, A, B 순으로 하면 배터리 잔량과 온도 차이가 줄어듭니다.
- 가능하면 Release 빌드로 잽니다. Debug 빌드는 5초마다 상태를 읽으므로 `-igfxnodiag`로 끄고 재세요.
- boot-arg를 바꾸면 재부팅합니다. 재부팅 후 같은 대기 시간을 둡니다.

## 3. 시나리오

옵션마다 효과가 나는 상황이 다릅니다. 아래를 각각 측정합니다.

| 시나리오 | 방법 | 주로 보는 옵션 |
| --- | --- | --- |
| 완전 idle | 화면을 켜 둔 채 정지 화면(예: 빈 텍스트 편집기)을 10분 | FBC, PSR |
| 가벼운 갱신 | 같은 문서를 일정 속도로 자동 스크롤, 또는 커서만 깜빡이는 편집기 | 파워 게이팅, FBC |
| 영상 재생 | 같은 로컬 파일을 같은 플레이어에서 반복 재생(내장 디스플레이, 전체 화면 아님) | 파워 게이팅(media) |
| 화면 꺼짐 | 디스플레이 끄기 후 대기 | 기준선(옵션 효과 없음) |

화면 꺼짐 시나리오는 옵션과 무관한 기준선이므로, 다른 측정이 이 값 위에서 얼마나 차이 나는지 보는 용도입니다.

## 4. 전력을 재는 방법

### 4.1 배터리 방전 전류 (가장 간단)

```sh
ioreg -rn AppleSmartBattery | grep -E '"(Voltage|Amperage|InstantAmperage|CurrentCapacity|MaxCapacity)"'
```

- 전력(W) ≈ Voltage(mV) × |InstantAmperage|(mA) ÷ 1,000,000
- `Amperage`와 `InstantAmperage`는 방전 중 음수이며, 부호 없는 64비트 값으로 보일 수 있습니다. 그런 경우 `2^64`를 빼서 해석합니다.
- 이 큰 수는 awk로 빼면 안 됩니다. awk의 숫자는 정밀도가 모자라 결과가 0이 됩니다. bash의 `$((값))`은 음수로 바꿔 줍니다.
- 값이 흔들리고 60초에 한 번쯤만 갱신되는 기기도 있으니, 10분 이상 평균을 냅니다. `Tools/weg-power.sh`가 이 일을 합니다.

```sh
Tools/weg-power.sh -l "설정 이름"         # 어댑터를 뽑고, 기본 30분
sudo Tools/weg-power.sh -l "설정 이름"    # CPU+GPU 패키지 전력(4.2)도 함께
```

결과는 `~/weg-power.csv`에 한 줄씩 쌓입니다. `-m`으로 분, `-f`로 파일을 바꿉니다. 잠자기, 밝기 변화, 어댑터 연결이 있었던 측정은 표시해 두고 비교에서 뺍니다. 설정마다 같은 이름으로 3번 이상 잰 뒤 `Tools/weg-power.sh -r`로 비교합니다.

해킹토시에서는 `SMCBatteryManager`(VirtualSMC)가 있어야 `AppleSmartBattery`가 나옵니다. 배터리 통계의 갱신이 느린 기기도 있으니, 평균 구간을 길게 잡으세요.

### 4.2 powermetrics

```sh
sudo powermetrics --samplers cpu_power,gpu_power,smc -i 5000 -n 24
```

- 패키지 전력(CPU/GPU/DRAM 구분)과 GPU 전력이 나올 수 있습니다. 항목은 macOS 버전과 CPU에 따라 다르고, 일부 항목이 없을 수 있습니다.
- Intel 맥 기준으로 `gpu_power`에는 내장 GPU의 주파수와 residency가 나옵니다. 값이 없다면 이 방법은 쓸 수 없습니다.
- 이 명령은 약간의 CPU 부하를 줍니다. 모든 설정에서 같은 간격으로 실행하세요.

### 4.3 Intel Power Gadget

Intel Power Gadget은 패키지, IA(코어), GT(내장 GPU) 전력을 RAPL로 읽습니다. 배포가 종료되어 새 환경에서는 구하기 어려울 수 있고, 지원 버전은 확인하세요. 설치되어 있다면 GT 전력이 파워 게이팅이나 FBC 효과를 가장 직접적으로 보여 줍니다. 주의할 점은 이 값이 패키지 안의 일부이므로 화면과 시스템 나머지 전력은 반영하지 않는다는 것입니다.

### 4.4 외부 전력계 (교차 확인)

어댑터 쪽에 USB‑C 전력계나 콘센트 전력계를 연결해, 배터리를 분리하거나 완충 상태에서 측정하는 방법입니다. 소프트웨어 값이 의심스러울 때의 기준으로 씁니다. 충전기 효율과 배터리 충전 전력이 섞이므로 절대값보다 설정 간 차이를 봅니다.

## 5. GPU 상태를 직접 보는 방법

전력 값이 같을 때 원인을 찾는 용도입니다.

- **RC6 상주율 (Debug 빌드, `igfxpwr=1`)**: `weg-power-rc6-permille`. 값이 1000에 가까울수록 GPU가 RC6에 있었다는 뜻입니다. 파워 게이팅은 RC6가 아닌 구간에서만 효과가 있으므로, 이 값이 이미 높으면 기대할 몫이 작습니다.
- **FBC/PSR 상태**: Debug 빌드의 `weg-power-fbc-control-raw`, `weg-power-psr1-status-raw`, `weg-power-psr2-status-raw`. 원시 레지스터 값이므로 의미는 레지스터 정의에서 해석해야 합니다.
- **DC 상태 진입 횟수**: `weg-power-dc3-dc5-count`, `weg-power-dc5-dc6-count`. 시간이 지나도 증가하지 않으면 DC 상태에 못 들어가는 것입니다.

`ioreg -l | grep 'weg-power'`로 한꺼번에 볼 수 있습니다. 이 속성들은 Debug 빌드에서만 게시됩니다.

## 6. 기록하고 해석하기

설정마다 아래 표를 채우세요.

| 설정 | 시나리오 | 평균 전력(W) | 편차 | 반복 횟수 | 로그 확인 |
| --- | --- | --- | --- | --- | --- |
| 기준(옵션 없음) | idle | | | | |
| `igfxfbc=1` | idle | | | | |
| `igfxpwr=1024` | 영상 재생 | | | | |

해석 기준:

- 설정 간 차이가 편차보다 작으면 효과가 있다고 말할 수 없습니다.
- 차이가 있어도 로그에서 옵션이 적용되지 않았다면, 다른 요인(온도, 백그라운드 작업)일 가능성이 큽니다.
- 효과가 없거나 증가하면 옵션을 빼고 기준선으로 돌아가 다시 측정하세요. 증가했다면 FBC나 PSR이 오히려 깜빡임, 화면 재구성 같은 추가 작업을 만든 경우가 있습니다.

## 7. 알려진 한계

- 이 문서의 수치 해석 방법은 일반적인 방법이며, 이 브랜치의 옵션에 대해 실제로 측정해 본 결과는 없습니다.
- `powermetrics`와 `AppleSmartBattery`의 항목은 하드웨어와 macOS 버전에 따라 다릅니다.
- 배터리 전류는 갱신 주기가 길고 노이즈가 커서, 수십 mW 단위의 차이는 이 방법만으로 구분하기 어렵습니다.
