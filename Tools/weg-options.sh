#!/bin/bash
#
#  weg-options.sh
#  Asks which power and performance options of this fork you want and prints the boot-args, or the IGPU
#  DeviceProperties, for them. See usage() below. It only prints: no file, NVRAM variable or EFI is changed.
#
#  Works with the bash 3.2 of macOS, and without a file: bash -c "$(curl -fsSL URL)" weg-options [options]
#

# name | igfxpwr bit | switch that turns it off | property that turns it off | tested | description
BITS='fbc|2|-igfxnofbc|disable-fbc|l|FBC: frame buffer compression (needs enough DVMT)
cdclk|4|-igfxnocdclk|disable-dynamic-cdclk|l|Dynamic CDCLK: the slowest display clock the mode allows
pg|1024|-igfxnopg|disable-power-gating|y|Power gating of idle GPU parts
sagv|8192|-igfxnosagv|disable-sagv|n|SAGV: system agent voltage and clock scaling
dcpr|32768|-igfxnodcprwa|disable-chicken-dcpr-workaround|n|i915 workaround WaEnableChickenDCPR
rc6wa|65536|-igfxnorc6wa|disable-rc6-entry-latency-workaround|n|i915 workaround WAC6entrylatency
ipc|131072|-igfxnoipc|disable-ipc|n|IPC: display memory priority (equal memory channels only)
rc6cfg|262144|-igfxnorc6cfg|disable-rc6-timers|n|RC6 timers of i915
ring|524288|-igfxnoring|disable-ring-frequency-table|n|Ring frequency table (can cost power under load)
rps|1048576|-igfxnorpscfg|disable-rps-defaults|n|RPS defaults: video frequency and idle hysteresis
tlb|2097152|-igfxnotlb|disable-gpgpu-tlb-workaround|n|GPGPU TLB share for compute
rpe|4194304|-igfxnorpe|disable-efficient-frequency|n|Efficient frequency of the pcode, used by governor'

# name | tested | description
EXTRAS='governor|n|GPU frequency policy of Linux, favours page flips (igfxrpsc=6)
rps7|l|The same on GPU interrupts, with boosts for late frames and the full clock on battery, too (igfxrpsc=7, not on master)
flipboost|n|GPU boost for a late animation frame, turns on governor (-igfxflipboost)
drrs|y|DRRS: lower refresh rate while the screen is still
drrsbat|n|DRRS on battery only
psr|n|PSR1: the panel keeps a still screen itself, on a panel that supports it (-igfxpsr)
psr2|n|PSR2: only the changed lines are sent to the panel, on a panel that supports it, else PSR1 (-igfxpsr2)
drrsforce|n|DRRS even if the firmware (VBT) does not declare it, may flicker (Personal never asks it)
dpst|l|DPST: content adaptive backlight. 1 measures only, 2/3/4 up to 10/20/30%
dmc|y|Load the DMC firmware for DC5/DC6 (needs the firmware file)
dc6|y|dc6config=1: leave DC6 to the hardware
s4|n|Fix for a black screen after hibernation (-igfxs4cycle)
fixed|y|Fixed CDCLK 337, 450 or 540 instead of the dynamic one
guc|l|Scheduling by the GuC firmware of Intel, an experiment without a known gain (igfxfw=1, macOS 15.8.2; 13, 14 and 26 never booted, not on master)
lifecycle|n|Check and restart FBC after every wake, for glitches after sleep (CFL driver of macOS 15.8.2; 13.7.7, 14.8.10 and 26.7.5 never booted, -igfxpmlifecycle)
dynfbc|l|Dynamic FBC, turns on fbc and the FBC timer guard too. Has panicked in earlier testing (-igfxdynfbc)'

BRANCH=""; PRESET=""; ON=""; OFF=""; DEBUG=0; MERGE=""; HAVE_MERGE=0; MODE=ask; EXPLAIN=""
SELECTED=" "; DPST=0; FIXED=0; MASK=0; KEEP=0; REPLACED=""
# rps7 and guc: in experimental and Personal, not in master
EXPERIMENTAL=0

fail() { echo "ERROR: $1" >&2; exit 1; }
usage() {
  cat <<'EOF'
Asks which power and performance options of this fork you want and prints the boot-args, or the IGPU
DeviceProperties, for them. It can also explain boot-args you already have.
It only prints: no file, NVRAM variable or EFI is changed.

Usage: ./Tools/weg-options.sh [options]
   or: bash -c "$(curl -fsSL https://raw.githubusercontent.com/amane1234/WhateverGreen/master/Tools/weg-options.sh)" weg-options [options]

  (no options)                 Ask step by step
  -b, --branch NAME            The branch the kext was built from: master, experimental or personal
  -p, --preset NAME            basic, linux or battery
      --on LIST, --off LIST    Turn features on or off by name, e.g. --on drrs,dpst=2 --off ipc
  -d, --debug                  Add igfxpwr=1, for Debug builds older than -igfxnodiag
      --merge "ARGS"           Merge with these boot-args (default when asked: those of the running system)
  -e, --explain ["ARGS"]       Explain boot-args (default: those of the running system)
  -l, --list                   List the features and their names
  -h, --help                   Show this help
EOF
}

running_args() { sysctl -n kern.bootargs 2>/dev/null || true; }
has() { case "$SELECTED" in *" $1 "*) return 0 ;; *) return 1 ;; esac; }
add() { has "$1" || SELECTED="$SELECTED$1 "; }
del() { SELECTED="$(printf '%s' "$SELECTED" | sed "s/ $1 / /g")"; }

known() { printf '%s\n%s\n' "$BITS" "$EXTRAS" | cut -d'|' -f1 | grep -qx -- "$1"; }

# Turn a feature on, with its value if it has one
turn_on() {
  local name="${1%%=*}" value=""
  case "$1" in *=*) value="${1#*=}" ;; esac
  known "$name" || fail "unknown feature: $name (--list)"
  case "$name" in
    dpst)
      value="${value:-1}"
      case "$value" in 1|2|3|4) DPST="$value" ;; *) fail "dpst=1..4" ;; esac ;;
    fixed)
      value="${value:-337}"
      case "$value" in 337|450|540) FIXED="$value" ;; *) fail "fixed=337, 450, 540" ;; esac
      del cdclk ;;
    cdclk) [ -z "$value" ] || fail "$name=$value"; del fixed; FIXED=0 ;;
    *) [ -z "$value" ] || fail "$name=$value" ;;
  esac
  add "$name"
  case "$name" in drrsbat|drrsforce) add drrs ;; esac
  [ "$name" = flipboost ] && { add governor; add rpe; }
  [ "$name" = governor ] && add rpe
  case "$name" in rps7) add governor; add rpe; add rps7 ;; esac
  [ "$name" = dynfbc ] && add fbc
  return 0
}

turn_off() {
  known "$1" || fail "unknown feature: $1 (--list)"
  del "$1"
  case "$1" in dpst) DPST=0 ;; fixed) FIXED=0 ;; drrs) del drrsbat; del drrsforce ;; fbc) del dynfbc ;; governor) del flipboost; del rps7 ;; psr) del psr2 ;; esac
}

preset() {
  case "$1" in
    basic)
      # On Personal the basic set is what the branch turns on by itself
      if [ "$BRANCH" = personal ]; then
        for f in $(printf '%s\n' "$BITS" | cut -d'|' -f1); do turn_on "$f"; done
      else
        for f in fbc cdclk pg sagv dcpr rc6wa; do turn_on $f; done
      fi ;;
    linux|battery)
      for f in $(printf '%s\n' "$BITS" | cut -d'|' -f1); do turn_on "$f"; done
      for f in governor drrs dmc dc6; do turn_on $f; done
      if [ "$1" = battery ]; then turn_on dpst=2; turn_off ring; fi ;;
    *) fail "the presets are basic, linux and battery" ;;
  esac
}

ask() { # question, default -> ANSWER
  printf '%s [%s]: ' "$1" "$2"
  IFS= read -r ANSWER || { echo; exit 1; }
  ANSWER="$(printf '%s' "$ANSWER" | tr -d '[:space:]' | tr '[:upper:]' '[:lower:]')"
  [ -n "$ANSWER" ] || ANSWER="$2"
}

yes_no() { # question, default y/n
  while :; do
    ask "$1 (y/n)" "$2"
    case "$ANSWER" in y|yes) return 0 ;; n|no) return 1 ;; esac
  done
}

mark() {
  case "$1" in
    y) printf '%s' " [seen working]" ;;
    l) printf '%s' " [works on one laptop]" ;;
    *) printf '%s' " [not tested]" ;;
  esac
}

list() {
  local name bit off prop tested text
  echo "igfxpwr features (on by default on Personal)"
  while IFS='|' read -r name bit off prop tested text; do
    printf '  %-9s %-8s %s%s\n' "$name" "$bit" "$text" "$(mark "$tested")"
  done <<EOF
$BITS
EOF
  echo; echo "Other features"
  while IFS='|' read -r name tested text; do
    printf '  %-9s %-8s %s%s\n' "$name" "" "$text" "$(mark "$tested")"
  done <<EOF
$EXTRAS
EOF
}

le32() { # number -> the 4 bytes in hex, little-endian
  printf '%02X%02X%02X%02X' $(($1 & 255)) $((($1 >> 8) & 255)) $((($1 >> 16) & 255)) $((($1 >> 24) & 255))
}

# Fills ARGS and PROPS ("name number" per line)
build() {
  local name bit off prop tested text
  ARGS=""; PROPS=""; MASK=0
  arg() { ARGS="$ARGS${ARGS:+ }$1"; }
  property() { PROPS="$PROPS$1 $2
"; }
  while IFS='|' read -r name bit off prop tested text; do
    if has "$name"; then
      [ "$BRANCH" = master ] && MASK=$((MASK + bit))
    elif [ "$BRANCH" = personal ]; then
      # A fixed clock wins over the dynamic one by itself
      if [ "$name" = cdclk ] && has fixed; then continue; fi
      arg "$off"; property "$prop" 1
    fi
  done <<EOF
$BITS
EOF
  [ "$DEBUG" = 1 ] && MASK=$((MASK + 1))
  MASK=$((MASK | KEEP))
  if [ "$MASK" -gt 0 ]; then arg "igfxpwr=$MASK"; property igfxpwr "$MASK"; fi
  if has rps7; then arg igfxrpsc=7; property rps-control 7
  elif has governor; then arg igfxrpsc=6; property rps-control 6; fi
  if has guc; then arg igfxfw=1; property igfxfw 1; fi
  if has flipboost; then arg -igfxflipboost; property enable-flip-boost 1; fi
  if has fixed; then arg "igfxcdclk=$FIXED"; property cdclk-freq "$FIXED"; fi
  if has drrs; then arg -igfxdrrs; property enable-drrs 1; fi
  # PSR2 includes PSR1, which it falls back to
  if has psr2; then arg -igfxpsr2; property enable-psr2 1
  elif has psr; then arg -igfxpsr; property enable-psr 1; fi
  if has drrsbat; then arg -igfxdrrsbat; property drrs-battery-only 1; fi
  if has drrsforce; then arg -igfxdrrsforce; property force-drrs 1; fi
  if has dpst; then arg "igfxdpst=$DPST"; property dpst-level "$DPST"; fi
  if has dmc; then arg -igfxdmc; property enable-dmc-load 1; fi
  if has dc6; then arg dc6config=1; property dc6config 1; fi
  if has dynfbc; then
    arg -igfxdynfbc; property enable-dynamic-fbc 1
    # lifecycle has the guard built in
    if ! has lifecycle; then arg -igfxfbctimerguard; property enable-fbc-timer-guard 1; fi
  fi
  if has lifecycle; then arg -igfxpmlifecycle; property enable-pm-lifecycle 1; fi
  if has s4 && [ "$BRANCH" = master ]; then arg -igfxs4cycle; property enable-hibernate-display-cycle 1; fi
  if ! has s4 && [ "$BRANCH" = personal ]; then arg -igfxnos4fix; fi
  return 0
}

# Boot-args this script sets, which a merge replaces
managed() {
  case "$1" in
    igfxpwr=*|igfxrpsc=*|igfxcdclk=*|igfxdpst=*|dc6config=*|-igfxpsr|-igfxpsr2|-igfxdrrs|-igfxdrrsbat|-igfxdrrsforce|-igfxdmc|-igfxs4cycle|-igfxnos4fix|-igfxpmlifecycle|-igfxdynfbc|-igfxfbctimerguard|-igfxflipboost|igfxfw=1) return 0 ;;
    igfxfw=*) if has guc; then return 0; fi ;;
  esac
  printf '%s\n' "$BITS" | cut -d'|' -f3 | grep -qx -- "$1"
}

# A number as the kernel reads it, or nothing
number() {
  case "$1" in
    0x*|0X*) printf '%s' "${1#0?}" | grep -Eq '^[0-9a-fA-F]{1,8}$' && echo $(($1)) ;;
    *) printf '%s' "$1" | grep -Eq '^(0|[1-9][0-9]{0,9})$' && echo $(($1)) ;;
  esac
}

# The bits of an igfxpwr in these boot-args that no feature here stands for -> KEEP
keep_bits() {
  local word value own=1 bit
  for bit in $(printf '%s\n' "$BITS" | cut -d'|' -f2); do own=$((own | bit)); done
  set -f
  for word in $1; do
    case "$word" in igfxpwr=*) value="$(number "${word#*=}")"; KEEP=$((${value:-0} & 8388607 & ~own)) ;; esac
  done
  set +f
}

merge() { # existing boot-args -> MERGED, and what it takes out -> REPLACED
  local word
  MERGED=""; REPLACED=""
  set -f
  for word in $1; do
    if managed "$word"; then
      case " $ARGS " in *" $word "*) ;; *) REPLACED="$REPLACED${REPLACED:+ }$word" ;; esac
    else
      MERGED="$MERGED${MERGED:+ }$word"
    fi
  done
  set +f
  MERGED="$MERGED${MERGED:+${ARGS:+ }}$ARGS"
}

warnings() { # all boot-args of the result
  local model all=" $1 " firmware="/Library/Application Support/WhateverGreen/kbl_dmc_ver1_04.bin"
  warn() { echo "  ! $1"; }
  if [ "$(uname)" = Darwin ]; then
    model="$(sysctl -n machdep.cpu.model 2>/dev/null)"
    case "$model" in
      142|158|165|166) ;;
      ?*) warn "This CPU (model $model) does not look like Kaby, Coffee or Comet Lake, which these options need." ;;
    esac
    if has dmc && [ ! -f "$firmware" ]; then
      warn "The DMC firmware file is missing: $firmware"
    fi
  elif has dmc; then
    warn "The DMC firmware file is needed: $firmware"
  fi
  if has dpst && [ "$DPST" -gt 1 ]; then
    warn "Use DPST level 1 first: a white screen must read 0 and a black one 30. Not for work with colors."
    case "$all" in *" -igfxblt "*) warn "With -igfxblt DPST only measures, except on macOS 15.8.2. Use -igfxblr there." ;; esac
  fi
  case "$all" in *" -igfxs4handoff "*)
    case "$all" in *" -igfxnos4fix "*) warn "-igfxs4handoff with -igfxnos4fix: nothing turns the display off and on if it stays black after hibernation." ;; esac ;;
  esac
  if has fixed; then
    warn "Fixed CDCLK: modes the clock cannot feed, such as 4K at 60 Hz, disappear."
  fi
  if has drrs && ! has drrsforce && [ "$BRANCH" = master ]; then
    warn "DRRS on master needs a VBT that declares it. If the rate never drops, try drrsforce, which may flicker."
  fi
  if has psr || has psr2; then
    if has psr2; then warn "PSR2 never ran on a panel at all: parts of the screen may not update, and what is drawn without the GPU (a panic screen) may not show. Without -igfxpsr2, try -igfxpsr."; fi
    warn "PSR was never tested on a panel that supports it: the screen may freeze or flicker. Try it from a USB EFI and see weg-psr-status in ioreg."
    if [ $((MASK & 16)) -ne 0 ]; then warn "igfxpwr=$MASK contains 16, which turns PSR off."; fi
    if has drrs; then warn "PSR and DRRS are not used together: DRRS runs only if PSR cannot be used."; fi
  fi
  if has rps7; then
    warn "igfxrpsc=7 uses the full GPU clock on battery, which can cost power. igfxrpsc=6 does not."
    if has flipboost; then warn "flipboost does nothing with rps7, which has its own boost for late frames."; fi
  fi
  if has guc; then
    warn "igfxfw=1 is an experiment, tested on one Comet Lake laptop. It needs the accelerator driver of macOS 15.8.2, or that of 13.7.7, 14.8.10 or 26.7.5, which were never booted."
  fi
  if has rpe && ! has governor && [ "$BRANCH" = master ]; then
    warn "The efficient frequency (rpe) does nothing without governor."
  fi
  if has fbc; then
    warn "FBC needs a DVMT of 96 MB, or 128 MB for 1920x1080 HiDPI (0x3E9B0000 and others with 57 MB stolen). With less it stays off."
  fi
  if has dynfbc; then
    warn "Dynamic FBC has panicked in earlier testing. Try it alone, with an EFI without it at hand."
  fi
  if has lifecycle && [ "$BRANCH" = master ] && ! has fbc; then
    warn "lifecycle has no FBC to look after without fbc."
  fi
  case "$all" in *" igfxfw=2 "*) warn "With igfxfw=2 (Apple GuC) pg, rc6cfg and rps do not work." ;; esac
  warn "Debug builds show what is going on: ioreg -lw0 | grep weg-   (-igfxnodiag turns that off)"
  warn "DeviceProperties already in config.plist are not looked at. Remove those of features you turn off."
  warn "Back up a working EFI to a USB drive first, and add one option per boot."
}

result() {
  local name number merged_from=""
  [ "$HAVE_MERGE" = 1 ] && keep_bits "$MERGE"
  build
  echo; echo "=================================================="
  if [ "$BRANCH$EXPERIMENTAL" = master1 ]; then echo "Branch: experimental"; else echo "Branch: $BRANCH"; fi
  echo
  echo "[1] For boot-args"
  echo
  echo "    ${ARGS:-(nothing: this is the default of the branch)}"
  if [ "$HAVE_MERGE" = 1 ]; then
    merge "$MERGE"
    echo; echo "    Merged with the boot-args you have:"
    echo; echo "    $MERGED"
    if [ -n "$REPLACED" ]; then
      echo; echo "    Taken out or changed: $REPLACED"
    fi
    merged_from="$MERGED"
  fi
  echo; echo "[2] Or as DeviceProperties of the IGPU (use one of the two; a boot-arg wins)"
  echo; echo "    PciRoot(0x0)/Pci(0x2,0x0)"
  if [ -n "$PROPS" ]; then
    printf '%s' "$PROPS" | while read -r name number; do
      printf '      %-40s Data  %s\n' "$name" "$(le32 "$number")"
    done
  else
    echo "      (none)"
  fi
  if [ "$BRANCH" = personal ] && ! has s4; then
    echo "      (-igfxnos4fix is a boot-arg only)"
  fi
  echo; echo "Notes"
  warnings "${merged_from:-$ARGS}"
  echo "=================================================="
}

explain() {
  local args="$1" word name bit off prop tested text value key rest found
  [ -n "$args" ] || fail "no boot-args to explain"
  echo "$args"; echo
  set -f
  for word in $args; do
    found=1; value=""; key="$word"
    case "$word" in
      igfxpwr=*|igfxrpsc=*|igfxcdclk=*|igfxdpst=*|igfxfbc=*|igfxfw=*|igfxgtfloor=*|igfxs4cycledelay=*|igfxeu=*|dc6config=*)
        value="$(number "${word#*=}")"
        if [ -z "$value" ]; then echo "$word: not a number"; continue; fi
        key="${word%%=*}=$value" ;;
    esac
    case "$key" in
      igfxpwr=*)
        rest="$value"; echo "$word"
        while IFS='|' read -r name bit off prop tested text; do
          if [ $((rest & bit)) -ne 0 ]; then
            printf '    %8s  %s\n' "$bit" "$text"; rest=$((rest - bit))
          fi
        done <<EOF
1|1|||y|Diagnostics: weg-* properties (Debug builds, which do it by default)
$(printf '%s\n' "$BITS" | awk -F'|' '{print $2"|"$2"|"$3"|"$4"|"$5"|"$6}')
8|8|||n|CPU EPP steers the boost
16|16|||n|PSR off
32|32|||n|DC states limited to DC5
64|64|||n|DC5/DC6 off
128|128|||n|Forced complete modeset off
256|256|||n|Observe dynamic FBC (Debug builds)
512|512|||n|Report PSR
2048|2048|||n|Report SAGV writes
4096|4096|||n|Report the eDP link
16384|16384|||n|Keep managing SAGV
EOF
        [ "$rest" -eq 0 ] || echo "    unknown bits: $rest, so the driver ignores igfxpwr altogether"
        continue ;;
      igfxrpsc=6) echo "$word: GPU frequency policy of Linux, favours page flips" ;;
      igfxrpsc=7) echo "$word: GPU frequency policy of Linux on GPU interrupts, full clock on battery, too (not on master)" ;;
      igfxrpsc=0) echo "$word: RPS control off" ;;
      igfxrpsc=1) echo "$word: GPU boost under sustained load" ;;
      igfxrpsc=2) echo "$word: GPU always boosts to its maximum" ;;
      igfxrpsc=3) echo "$word: measures the GPU load only (Debug builds)" ;;
      igfxrpsc=4) echo "$word: GPU boost on measured load" ;;
      igfxrpsc=5) echo "$word: GPU boost on measured load, limited by battery and temperature" ;;
      igfxcdclk=0) echo "$word: display clock feature off" ;;
      igfxcdclk=1) echo "$word: dynamic CDCLK, the same as igfxpwr=4" ;;
      igfxcdclk=337|igfxcdclk=450|igfxcdclk=540) echo "$word: fixed display clock" ;;
      igfxdpst=0) echo "$word: DPST off" ;;
      igfxdpst=1) echo "$word: DPST, measures only" ;;
      igfxdpst=[234]) echo "$word: DPST, up to $(((value - 1) * 10))% less backlight" ;;
      igfxfbc=0) echo "$word: FBC not forced" ;;
      igfxfbc=1) echo "$word: FBC forced, safety checks only log" ;;
      igfxfbc=2) echo "$word: FBC and dynamic FBC forced (has panicked)" ;;
      igfxfw=0) echo "$word: scheduling by the driver, the default of PCs" ;;
      igfxfw=1) echo "$word: scheduling by the GuC firmware of Intel, experimental (macOS 15.8.2, not on master)" ;;
      igfxfw=2) echo "$word: Apple GuC; pg, rc6cfg and rps do not work" ;;
      igfxfw=3) echo "$word: as igfxfw=1 with the GuC 70.1.1 firmware, experimental (macOS 15.8.2, only the experiment-guc70 branch)" ;;
      igfxeu=4|igfxeu=6) echo "$word: EUs per subslice instead of 8, experimental, the GPU may hang" ;;
      dc6config=1) echo "$word: DC6 left to the hardware" ;;
      dc6config=3) echo "$word: Apple's default, the same as none" ;;
      dc6config=0|dc6config=2) echo "$word: DC6 setting of Apple's driver" ;;
      igfxgtfloor=0) echo "$word: minimum GPU frequency not changed" ;;
      igfxgtfloor=*) echo "$word: lowers the minimum GPU frequency requested with Apple GuC (igfxfw=2)" ;;
      igfxs4cycledelay=*) echo "$word: wait of the hibernation fix in milliseconds, at most 30000" ;;
      igfxrpsc=*|igfxcdclk=*|igfxdpst=*|igfxfbc=*|igfxeu=*|igfxfw=*|dc6config=*) echo "$word: NOT A VALID VALUE" ;;
      -igfxpmlifecycle) echo "$word: checks and restarts FBC after every wake (CFL driver of macOS 15.8.2; 13.7.7, 14.8.10 and 26.7.5 never booted)" ;;
      -igfxdynfbc) echo "$word: dynamic FBC, needs FBC (has panicked in earlier testing)" ;;
      -igfxblr) echo "$word: keeps the backlight PWM frequency of the firmware. On macOS 15.8.2 the right one of the two fixes" ;;
      -igfxblt) echo "$word: the same for drivers that write the backlight without a call (macOS 13.4 to 14). On 15.8.2 use -igfxblr" ;;
      -igfxbls) echo "$word: smooth brightness changes" ;;
      -igfxfbctimerguard) echo "$word: guards the FBC timer (CFL driver of macOS 15.8.2; 13.7.7, 14.8.10 and 26.7.5 never booted)" ;;
      -igfxvblboost|-igfxfreqprofile|-igfxrc6fix) echo "$word: was removed and does nothing, take it out" ;;
      -igfxpsr) echo "$word: PSR1, the panel keeps a still screen itself (never tested on a panel that supports it)" ;;
      -igfxpsr2) echo "$word: PSR2, only the changed lines are sent to the panel, else PSR1 (never run on a panel that supports it)" ;;
      -igfxdrrs) echo "$word: lower refresh rate while the screen is still" ;;
      -igfxdrrsbat) echo "$word: DRRS on battery only" ;;
      -igfxdrrsforce) echo "$word: DRRS without the VBT allowing it" ;;
      -igfxdmc) echo "$word: load the DMC firmware" ;;
      -igfxhuc) echo "$word: loads the Intel HuC firmware with igfxfw=1 (macOS 15.8.2, no gain seen)" ;;
      -igfxdither6) echo "$word: dithers a 6 bits per color internal panel to 6 bpc (not tested)" ;;
      -igfxs4cycle) echo "$word: display off and on after hibernation" ;;
      -igfxs4handoff) echo "$word: turns the display of the firmware off before the panel is lit after hibernation, without a second off and on (CFL framebuffer, on by default on Personal; KBL framebuffer only when given)" ;;
      -igfxnos4handoff) echo "$word: only the display off and on after hibernation, as before -igfxs4handoff (Personal)" ;;
      -igfxnos4fix) echo "$word: turns the hibernation fixes off (Personal)" ;;
      -igfxnodiag) echo "$word: turns the diagnostics of Debug builds off" ;;
      -igfxnofwwa) echo "$word: force wake workaround off, the driver of Apple wakes the GPU" ;;
      -igfxnointeractive) echo "$word: does not favour page flips" ;;
      -igfxflipboost) echo "$word: GPU boost for a late animation frame, with igfxrpsc=6" ;;
      *) found=0 ;;
    esac
    [ "$found" = 1 ] && continue
    rest="$(printf '%s\n' "$BITS" | awk -F'|' -v w="$word" '$3 == w {print $6}')"
    if [ -n "$rest" ]; then echo "$word: off - $rest"
    else echo "$word: (not an option of this script)"; fi
  done
  set +f
}

wizard() {
  local name bit off prop tested text current default
  echo "WhateverGreen option helper (Kaby, Coffee and Comet Lake graphics). It only prints values and changes nothing."
  echo
  if [ -z "$BRANCH" ]; then
    echo "Which branch was the kext built from?"
    echo "  1) Personal-(UHD-620)    (power features on by default)"
    echo "  2) master                (everything off by default)"
    echo "  3) experimental          (off by default, with igfxrpsc=7 and igfxfw=1)"
    while [ -z "$BRANCH" ]; do
      ask "Number" 1
      case "$ANSWER" in 1) BRANCH=personal; EXPERIMENTAL=1 ;; 2) BRANCH=master ;; 3) BRANCH=master; EXPERIMENTAL=1 ;; esac
    done
    echo
  fi
  if [ -z "$PRESET" ]; then
    echo "What do you want?"
    if [ "$BRANCH" = personal ]; then
      echo "  1) Basic: the defaults of this branch"
    else
      echo "  1) Basic: FBC, dynamic CDCLK, power gating, SAGV, i915 workarounds"
    fi
    echo "  2) Like Linux: all i915 defaults, frequency policy, DRRS, DMC, DC6"
    echo "  3) Battery: 2 + DPST up to 10%, without the ring frequency table"
    echo "  4) Choose one by one"
    while [ -z "$PRESET" ]; do
      ask "Number" 1
      case "$ANSWER" in 1) PRESET=basic ;; 2) PRESET=linux ;; 3) PRESET=battery ;; 4) PRESET=custom ;; esac
    done
    echo
  fi
  if [ "$PRESET" = custom ]; then
    default=n; [ "$BRANCH" = personal ] && default=y
    # The questions read the terminal, so the table comes through another descriptor
    while IFS='|' read -r name bit off prop tested text <&3; do
      if yes_no "$text$(mark "$tested")" "$default"; then turn_on "$name"; fi
    done 3<<EOF
$BITS
EOF
    while IFS='|' read -r name tested text <&3; do
      case "$name" in
        drrsbat) if ! has drrs; then continue; fi ;;
        drrsforce) if [ "$BRANCH" != master ] || ! has drrs; then continue; fi ;;
        flipboost) if ! has governor || has rps7; then continue; fi ;;
        rps7) if [ "$EXPERIMENTAL" = 0 ] || ! has governor; then continue; fi ;;
        guc) if [ "$EXPERIMENTAL" = 0 ]; then continue; fi ;;
      esac
      default=n; [ "$name" = s4 ] && [ "$BRANCH" = personal ] && default=y
      if yes_no "$text$(mark "$tested")" "$default"; then
        case "$name" in
          dpst)
            while :; do ask "  Level (1-4)" 1; case "$ANSWER" in [1-4]) break ;; esac; done
            turn_on "dpst=$ANSWER" ;;
          fixed)
            while :; do ask "  MHz (337/450/540)" 337; case "$ANSWER" in 337|450|540) break ;; esac; done
            turn_on "fixed=$ANSWER" ;;
          *) turn_on "$name" ;;
        esac
      fi
    done 3<<EOF
$EXTRAS
EOF
    echo
  else
    preset "$PRESET"
    [ "$BRANCH" = personal ] && add s4
  fi
  if [ "$HAVE_MERGE" = 0 ]; then
    current="$(running_args)"
    if [ -n "$current" ]; then
      echo; echo "Current boot-args: $current"
      if yes_no "Show the merged result, too?" y; then MERGE="$current"; HAVE_MERGE=1; fi
    fi
  fi
}

need() { [ $# -ge 2 ] || fail "$1 needs a value"; }

while [ $# -gt 0 ]; do
  case "$1" in
    -b|--branch) need "$@"
      case "$(printf '%s' "$2" | tr '[:upper:]' '[:lower:]')" in
        master|main) BRANCH=master; EXPERIMENTAL=0 ;;
        experimental) BRANCH=master; EXPERIMENTAL=1 ;;
        personal*) BRANCH=personal; EXPERIMENTAL=1 ;;
        *) fail "--branch master, experimental, personal" ;;
      esac; shift 2 ;;
    -p|--preset) need "$@"; PRESET="$2"; MODE=direct; shift 2 ;;
    --on) need "$@"; ON="$ON,$2"; MODE=direct; shift 2 ;;
    --off) need "$@"; OFF="$OFF,$2"; MODE=direct; shift 2 ;;
    -d|--debug) DEBUG=1; shift ;;
    --merge) need "$@"; MERGE="$2"; HAVE_MERGE=1; shift 2 ;;
    -e|--explain) MODE=explain; shift
      # Whatever follows is the boot-args, which can start with a dash themselves
      if [ -n "${1:-}" ]; then EXPLAIN="$1"; shift; fi ;;
    -l|--list) MODE=list; shift ;;
    -h|--help) usage; exit 0 ;;
    *) fail "unknown option: $1 (--help)" ;;
  esac
done

case "$MODE" in
  list) list; exit 0 ;;
  explain) explain "${EXPLAIN:-$(running_args)}"; exit 0 ;;
  ask) wizard ;;
  direct)
    [ -n "$BRANCH" ] || fail "add --branch master, experimental or personal"
    if [ -n "$PRESET" ]; then preset "$PRESET"
    elif [ "$BRANCH" = personal ]; then
      # Without a preset start from what the branch does by itself
      for name in $(printf '%s\n' "$BITS" | cut -d'|' -f1); do add "$name"; done
    fi
    [ "$BRANCH" = personal ] && add s4
    set -f
    for word in $(printf '%s' "$ON" | tr ',' ' '); do turn_on "$word"; done
    for word in $(printf '%s' "$OFF" | tr ',' ' '); do turn_off "$word"; done
    set +f ;;
esac
if [ "$BRANCH" = personal ] && has drrsforce; then fail "drrsforce is not needed on Personal, which does not ask the VBT"; fi
if [ "$EXPERIMENTAL" = 0 ] && { has rps7 || has guc; }; then fail "rps7 and guc do not exist on master"; fi
result
