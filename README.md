# WhateverGreen – `igfxfbc` (FBC / Dynamic FBC 강제 활성화)

이 브랜치(`force-fbc-bootarg`)는 WhateverGreen `experimental` 브랜치에 boot-arg `igfxfbc`를 추가한 실험용 버전입니다.
Intel 내장 GPU의 **FBC(Frame Buffer Compression)** 와 **동적 FBC(Dynamic FBC)** 를, 기존의 안전장치가 꺼 버리더라도 강제로 켜 둡니다.

> **실험용입니다.** stolen memory(DVMT)가 모자란 상태에서 강제하면 화면이 깨지거나 커널 패닉이 날 수 있습니다.
> 동적 FBC는 이전 테스트에서 패닉이 보고된 경로입니다. 이 브랜치는 빌드와 실기기 테스트를 거치지 않았습니다.

## boot-arg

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
| `igfxpwr=512` | PSR 보고: Apple 프레임버퍼가 PSR1/PSR2 enable 비트를 쓰는지 시스템 로그에 남깁니다. 아무것도 바꾸지 않습니다. 쓰지 않는다면 이 패널에서 PSR이 꺼져 있다는 뜻이며, 켜려면 이 빌드에 없는 전체 초기화 과정이 필요합니다. |
| `igfxpwr=8192` | **기본으로 켜져 있습니다.** SAGV(시스템 에이전트 전압/주파수 조절)를 Linux i915처럼 pcode 메일박스로 켭니다. 활성 파이프가 1개 이하이고 인터레이스가 아닐 때 켜고, 그렇지 않으면 끕니다. Linux가 하는 워터마크 검사는 할 수 없어서 화면 언더런, 깜빡임, 멈춤이 생길 수 있습니다. `-igfxnosagv`로 끌 수 있습니다. 프레임버퍼가 SAGV 제어를 직접 쓰거나 pcode가 거부하면 손대지 않습니다. 로그는 `SAGV:`로 시작합니다. |
| `igfxpwr=1024` | **기본으로 켜져 있습니다**(`-igfxnopg`로 끔). Apple 드라이버가 RC6를 켠 경우에 한해 render/media 파워 게이팅(`GEN9_PG_ENABLE` 0xA210, 유휴 히스테리시스 250)을 켭니다. Linux i915처럼 GT 등급과 무관하게 적용합니다. Apple GuC 사용 시에는 동작하지 않습니다. 결과는 시스템 로그(`igfx_pm`)의 `power gating:` 줄에 남습니다. |

전력 측정 방법은 [Manual/MeasuringPower.md](Manual/MeasuringPower.md)를 참고하세요.

Linux i915의 기본값에 맞춰 FBC, 파워 게이팅, SAGV는 `igfxpwr`와 상관없이 항상 켜집니다(Kaby/Coffee/Comet Lake). 끄는 boot-arg는 각각 `-igfxnofbc`, `-igfxnopg`, `-igfxnosagv`이고, IGPU 프로퍼티 `disable-fbc`, `disable-power-gating`, `disable-sagv`(값은 무관, 있기만 하면 됨)로도 끌 수 있습니다. `igfxfbc`도 같은 이름의 IGPU 프로퍼티(숫자)로 줄 수 있고 boot-arg가 우선합니다. `igfxpwr`는 boot-arg 대신 IGPU의 `igfxpwr` 프로퍼티(Number 또는 4바이트 Data, 예: `igfxpwr` = `<02000000>`은 `igfxpwr=2`)로도 줄 수 있고, 둘 다 있으면 boot-arg가 우선합니다. `igfxpwr`는 실험 옵션만 추가하므로 `igfxpwr=0`으로는 더 이상 끌 수 없습니다. 끄는 boot-arg는 `igfxpwr`와 `igfxfbc`보다 우선하며, `-igfxnofbc`가 있으면 `igfxfbc`는 무시됩니다. PSR, DC 상태, RC6는 Apple 드라이버가 요청한 것보다 낮추거나 보고만 할 수 있어서 기본값에 넣지 않았습니다. 컴파일과 실기 검증을 하지 않았습니다. `igfxpwr=1024`는 RC6 자체를 켜지는 않습니다.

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
2. 먼저 `igfxfbc=1`로 확인하고, 문제가 없을 때 `igfxfbc=2`로 올리세요.
3. 문제가 생기면 boot-arg를 지우면 기존(안전장치가 켜진) 동작으로 돌아갑니다.
4. 강제된 경우에는 시스템 로그에서 `igfx`로 검색하면 어떤 검사가 무시되었는지 볼 수 있습니다. IORegistry의 `weg-fbc-validation`에도 `forced on by igfxfbc although: …`로 남습니다.
5. `igfxfbc`는 Kaby/Coffee/Comet Lake에서만 동작하며, 그 밖의 환경에서는 무시했다는 로그만 남습니다. `-igfxpmlifecycle`과 함께 쓰면 동적 FBC 타이머 가드도 메모리 예산 때문에 막지 않습니다.

## 소스 위치

| 파일 | 내용 |
| --- | --- |
| `WhateverGreen/kern_igfx.cpp` | boot-arg 파싱(`processKernel`), 플랫폼 플래그 처리(`applyPowerFlags`), 감독 veto 우회(`wrapWriteFBCControl`, `refreshFBC`), 로그(`noteForcedFBC`) |
| `WhateverGreen/kern_igfx.hpp` | `forceFBC`, `forceDynamicFBC`, `noteForcedFBC` 선언 |
| `Manual/IntelPowerExperiments.md` | 기존 `igfxpwr` 등 전원 실험 옵션과 FBC 관련 상세 설명 |
| `Changelog.md` | 변경 내역 |

## 빌드

Xcode로 `WhateverGreen.xcodeproj`를 빌드합니다. 로그와 `weg-*` IORegistry 속성은 Debug 빌드에서만 나옵니다.

## 라이선스

원본 WhateverGreen의 라이선스를 따릅니다. `LICENSE.txt`를 참고하세요.
