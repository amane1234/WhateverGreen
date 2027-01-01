#!/bin/bash
# Measures the power of the whole system and appends one row to a CSV file.
#   battery: discharge of the battery, so everything the laptop draws. Needs the charger unplugged
#   package: CPU + GPU package from powermetrics, only under sudo
# Changes no setting.
set -u

usage() {
	cat <<EOF
사용법: [sudo] $0 [-m 분] [-l 이름] [-f 결과.csv]
  -m  측정 시간 (기본 30, 최소 2). 배터리 값은 60초에 한 번쯤 갱신되어 짧으면 부정확합니다
  -l  비교할 때 알아볼 이름. 예: -l "fw1 rps7 idle"
  -f  결과를 쌓을 파일 (기본 ~/weg-power.csv)
  -r  쌓인 결과를 이름별로 비교 (재지 않음)
  -t  계산 자체 검사
어댑터를 뽑고 실행하세요. sudo로 실행하면 CPU+GPU 패키지 전력도 함께 잽니다.
EOF
}

# ioreg prints negative numbers as unsigned 64-bit: bash arithmetic wraps them back, awk would give 0
milliwatts() { local ma=$(($2)); echo $(($1 * ${ma#-} / 1000)); }
watts() { awk -v mw="$1" -v n="${2:-1}" 'BEGIN { if (n) printf "%.2f", mw / n / 1000 }'; }
# mAh before, mAh after, seconds, average mV
capacity_watts() { awk -v a="$1" -v b="$2" -v s="$3" -v mv="$4" 'BEGIN { if (s > 0) printf "%.2f", (a - b) * mv / 1e6 * 3600 / s }'; }
field() { printf '%s\n' "$battery" | sed -n "s/^ *\"$1\" = //p"; }
read_battery() { battery=$(ioreg -rn AppleSmartBattery -w0); }
# a video screen saver decodes the whole time
saver() { ps -A -o %cpu=,comm= | awk '/WallpaperVideoExtension|ScreenSaverEngine|legacyScreenSaver/ && $1 > 2 { found = 1 } END { exit !found }'; }
quote() { printf '"%s"' "${1//\"/\"\"}"; }
brightness() { ioreg -rc AppleBacklightDisplay -w0 | sed -n 's/.*"brightness"={[^}]*"value"=\([0-9]*\).*/\1/p' | head -1; }
# standard error of the mean from the count, sum and sum of squares of the readings, in W
error_watts() { awk -v n="$1" -v s="$2" -v q="$3" 'BEGIN { if (n > 1) { v = (q - s * s / n) / (n - 1); printf "%.2f", sqrt((v > 0 ? v : 0) / n) / 1000 } }'; }

# Valid battery runs per label, each compared with the first label
report() {
	awk -F, '
		NR == 1 || $4 != "yes" || $5 == "" { next }
		!($2 in n) { order[++labels] = $2 }
		{ n[$2]++; s[$2] += $5; q[$2] += $5 * $5 }
		END {
			if (!labels) { print "비교할 유효한 배터리 측정이 없습니다"; exit }
			for (i = 1; i <= labels; i++) {
				l = order[i]; m = s[l] / n[l]; v = n[l] > 1 ? (q[l] - n[l] * m * m) / (n[l] - 1) : 0
				if (v < 0) v = 0
				if (i == 1) { m1 = m; v1 = v; n1 = n[l]; verdict = "기준" }
				else if (n[l] < 3 || n1 < 3) verdict = "판단 불가: 양쪽 3번 이상 필요"
				else {
					d = m - m1; a = d < 0 ? -d : d
					verdict = sprintf("%+.2f W, %s", d, a > 2 * sqrt(v / n[l] + v1 / n1) ? "차이 있음" : "편차 안이라 차이 없음")
				}
				printf "%s: %d번, 평균 %.2f W, 편차 %.2f W (%s)\n", l, n[l], m, sqrt(v), verdict
			}
		}' "$1"
}

selftest() {
	[ "$(milliwatts 15824 18446744073709551224)" = 6203 ] || { echo "FAIL: discharge"; exit 1; }
	[ "$(milliwatts 16000 500)" = 8000 ] || { echo "FAIL: positive"; exit 1; }
	[ "$(watts 12000 2)" = 6.00 ] || { echo "FAIL: average"; exit 1; }
	[ "$(capacity_watts 3166 3106 600 16000)" = 5.76 ] || { echo "FAIL: capacity"; exit 1; }
	battery='      "LegacyBatteryInfo" = {"Amperage"=0}
      "Amperage" = 42'
	[ "$(field Amperage)" = 42 ] || { echo "FAIL: field"; exit 1; }
	[ "$(error_watts 2 12000 80000000)" = 2.00 ] || { echo "FAIL: error"; exit 1; }
	local out
	out=$(printf 'h\nd,a,30,yes,5.0\nd,a,30,yes,5.2\nd,a,30,yes,5.1\nd,b,30,yes,4.0\nd,b,30,yes,4.1\nd,b,30,yes,4.2\nd,b,30,no,9\n' | report /dev/stdin)
	case $out in *"b: 3번, 평균 4.10 W"*"-1.00 W, 차이 있음"*) ;; *) echo "FAIL: report $out"; exit 1 ;; esac
	echo "selftest ok"
}

minutes=30 label="" csv="$HOME/weg-power.csv" compare=0
while getopts m:l:f:rth opt; do
	case $opt in
		m) minutes=$OPTARG ;;
		l) label=${OPTARG//,/ } ;;
		f) csv=$OPTARG ;;
		r) compare=1 ;;
		t) selftest; exit ;;
		h) usage; exit ;;
		*) usage; exit 2 ;;
	esac
done
if [ $compare = 1 ]; then report "$csv"; exit; fi
case $minutes in "" | *[!0-9]*) usage; exit 2 ;; esac
minutes=$((10#$minutes)) # $(( )) reads a leading 0 as octal
[ "$minutes" -ge 2 ] || { echo "-m은 2 이상이어야 합니다"; exit 2; }

root=0
[ "$(id -u)" = 0 ] && root=1
read_battery
use_battery=0
[ "$(field ExternalConnected)" = No ] && use_battery=1
if [ $use_battery = 0 ] && [ $root = 0 ]; then
	echo "잴 수 있는 것이 없습니다. 어댑터를 뽑거나(시스템 전체), sudo로 실행하세요(패키지)."
	exit 1
fi
[ $use_battery = 0 ] && echo "어댑터가 연결되어 있어 패키지 전력만 잽니다."

caffeinate -di -w $$ &  # keeps the screen on until this script ends
settle=${WEG_SETTLE:-60}
echo "${settle}초 뒤 ${minutes}분 동안 잽니다. 그동안 컴퓨터를 만지지 마세요."
sleep "$settle"
if saver; then echo "화면 보호기가 켜져 있습니다. 끄고 다시 실행하세요."; exit 1; fi

pm=""
log="${csv%.csv}-powermetrics-$(date +%Y%m%d-%H%M%S).txt"
if [ $root = 1 ]; then
	powermetrics --samplers cpu_power,gpu_power -i 5000 -n $((minutes * 12)) -o "$log" >/dev/null &
	pm=$!
fi
trap '[ -n "$pm" ] && kill "$pm" 2>/dev/null; echo "중단했습니다. 결과를 남기지 않습니다."; exit 130' INT TERM

read_battery
seen=$(field UpdateTime)
n=0 sum=0 squares=0 sumv=0 held=0 ticks=0 now_mw=0 low=0 high=0 cap1=0 cap2=0 time1=0 time2=0 gpu=0 gpus=0 cpu=0 loops=0
valid=yes
bright=$(brightness)
previous=$(date +%s)
end=$((previous + minutes * 60))
while [ "$(date +%s)" -lt $end ]; do
	caffeinate -u -t 15 & # counts as user input, so no screen saver starts
	sleep 10
	saver && valid="no: 화면 보호기"
	now=$(date +%s)
	[ $((now - previous)) -gt 60 ] && valid="no: 잠자기"
	previous=$now
	level=$(brightness)
	if [ -n "$level" ] && [ -n "$bright" ]; then
		moved=$((level - bright))
		# 3% of the backlight range of 1024
		[ ${moved#-} -gt 30 ] && valid="no: 밝기 변화"
	fi
	read_battery
	if [ $use_battery = 1 ] && [ "$(field ExternalConnected)" != No ]; then
		echo "어댑터가 연결되었습니다. 배터리 값은 버립니다."
		use_battery=0 n=0 ticks=0 valid="no: 어댑터"
	fi
	updated=$(field UpdateTime)
	if [ $use_battery = 1 ] && [ "$updated" != "$seen" ]; then
		seen=$updated
		mv=$(field Voltage)
		mw=$(milliwatts "$mv" "$(field InstantAmperage)")
		if [ "$mw" -gt 0 ]; then
			now_mw=$mw
			n=$((n + 1)) sum=$((sum + mw)) squares=$((squares + mw * mw)) sumv=$((sumv + mv))
			[ $n = 1 ] && low=$mw cap1=$(field AppleRawCurrentCapacity) time1=$updated
			cap2=$(field AppleRawCurrentCapacity) time2=$updated
			[ "$mw" -lt $low ] && low=$mw
			[ "$mw" -gt $high ] && high=$mw
			echo "  $(date +%T)  배터리 $(watts "$mw") W"
		fi
	fi
	# Weighted by time, not by reading: after an ACPI event the driver updates every second for a minute
	[ $n -gt 0 ] && held=$((held + now_mw)) ticks=$((ticks + 1))
	if mhz=$(sysctl -n debug.weg_gt_act_mhz 2>/dev/null); then
		gpu=$((gpu + mhz)) gpus=$((gpus + 1))
	fi
	cpu=$((cpu + $(ps -A -o %cpu= | awk '{ s += $1 } END { printf "%d", s }'))) loops=$((loops + 1))
done

package=""
if [ -n "$pm" ]; then
	wait "$pm"
	package=$(awk -F': ' '/package power \(CPUs\+GT\+SA\)/ { s += $2; n++ } END { if (n) printf "%.2f", s / n }' "$log")
	[ -z "$package" ] && echo "powermetrics에서 패키지 전력을 읽지 못했습니다. $log 를 확인하세요."
fi

average="" minimum="" maximum="" capacity="" error=""
if [ $ticks -gt 0 ]; then
	average=$(watts $held $ticks) error=$(error_watts $n $sum $squares) minimum=$(watts $low) maximum=$(watts $high)
	capacity=$(capacity_watts "$cap1" "$cap2" $((time2 - time1)) $((sumv / n)))
fi
gpu_mhz=""
[ $gpus -gt 0 ] && gpu_mhz=$((gpu / gpus))
kext=$(kextstat 2>/dev/null | sed -n 's/.*as.vit9696.WhateverGreen ([^)]*) \([0-9A-F]\{8\}\).*/\1/p')

[ -f "$csv" ] || echo "date,label,minutes,valid,battery_w,error_w,capacity_w,package_w,samples,battery_min_w,battery_max_w,gpu_mhz,cpu_pct,brightness,whatevergreen,boot_args" >"$csv"
echo "$(date '+%F %T'),$label,$minutes,$valid,$average,$error,$capacity,$package,$n,$minimum,$maximum,$gpu_mhz,$((cpu / loops)),$bright,$kext,$(quote "$(sysctl -n kern.bootargs)")" >>"$csv"
# sudo must not leave files the user cannot write to
if [ -n "${SUDO_USER:-}" ]; then
	chown "$SUDO_USER" "$csv"
	[ -f "$log" ] && chown "$SUDO_USER" "$log"
fi

echo
[ "$valid" != yes ] && echo "이 측정은 비교에서 제외됩니다 (${valid#no: })."
echo "시스템 전체(배터리): ${average:-없음} W ±${error:-?}  (최소 ${minimum:--}, 최대 ${maximum:--}, ${n}회)"
echo "용량 감소로 계산:     ${capacity:-없음} W"
if [ -n "$capacity" ] && awk -v a="$average" -v c="$capacity" 'BEGIN { d = a - c; exit !(d * d > (0.15 * a) * (0.15 * a)) }'; then
	echo "  두 방법이 15% 넘게 다릅니다. 더 길게 재야 믿을 수 있습니다."
fi
echo "CPU+GPU 패키지:       ${package:-없음 (sudo로 실행하면 잽니다)}${package:+ W}"
echo "평균 GPU ${gpu_mhz:-?} MHz, CPU 사용률 $((cpu / loops))% (코어 합), 밝기 ${bright:-?}"
echo
echo "이름별 비교 ($csv):"
report "$csv"
