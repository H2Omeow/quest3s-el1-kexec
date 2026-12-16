#!/bin/bash
# usage: run_handoff.sh <initrd path> <tag>
# 交接实验:推 initrd → 清 SDAM 0x48..0x7F → repin/prepare → stock 侧解绑 msm-dwc3 后 exec → 抓 ttyACM → 等回到 stock → 读 SDAM
SRC=$1; TAG=$2
D=/data/local/tmp/q3s/audit-r73-acm-1
W=/home/user/r73-lab-claude-review/r73-work
CAP=$W/caps/${TAG}_cap.txt
N=/sys/bus/nvmem/devices/spmi_sdam5/nvmem
settle(){ for i in $(seq 1 60); do up=$(timeout 5 adb shell cut -d. -f1 /proc/uptime 2>/dev/null|tr -d '\r'); bc=$(timeout 5 adb shell getprop sys.boot_completed 2>/dev/null|tr -d '\r'); [ "$bc" = 1 ] && [ -n "$up" ] && [ "$up" -ge "${SETTLE:-60}" ] 2>/dev/null && return 0; sleep 5; done; return 1; }
# 2026-12-14: the root tool failed right after boot in most runs but worked a few minutes later
rt2(){ settle; for i in 1 2; do bash /home/user/r73-lab-claude-review/root_tool >/dev/null 2>&1; u=$(adb shell id -u 2>/dev/null|tr -d '\r'); [ "$u" = "0" ] && { echo "  root OK (try $i)"; return 0; }; sleep 5; done; return 1; }
rt(){ rt2 && return 0
  echo "  root failed x2 -> adb reboot and retry"; adb reboot; sleep 20
  for i in $(seq 1 60); do [ "$(timeout 5 adb shell getprop sys.boot_completed 2>/dev/null|tr -d '\r')" = 1 ] && break; sleep 3; done; sleep 10
  rt2 && return 0; echo "  root FAIL"; return 1; }
asc(){ adb shell "dd if=$N bs=1 skip=$1 count=$2 2>/dev/null" 2>/dev/null | tr -d '\r' | tr -c '[:print:]' '.'; }
echo "=== $TAG ==="
while pgrep -f '[r]oot_tool|[f]uguquest' >/dev/null; do sleep 3; done
u=$(adb shell id -u 2>/dev/null|tr -d '\r'); [ "$u" = 0 ] || rt || exit 1
bat(){ adb shell dumpsys battery 2>/dev/null | tr -d '\r' | awk -F': ' '/^ *level:/{l=$2} /^ *status:/{st=$2} /^ *USB powered:/{u=$2} /^ *AC powered:/{a=$2} END{printf "%s%% status=%s usb=%s ac=%s", l, st, u, a}'; }
# 2026-12-14: the headset ran flat during a series of runs on a PC USB 2.0 port
# and stayed dark after a stock reboot. Refuse to exec below MINBAT (default 50).
B=$(bat); echo "battery: $B"; BC=${B%%%*}
case "$BC" in ''|*[!0-9]*) echo "BATTERY_UNKNOWN -> abort"; exit 1;; esac
[ "$BC" -ge "${MINBAT:-50}" ] || { echo "BATTERY_LOW ${BC}% < ${MINBAT:-50}% -> abort, charge first"; exit 1; }
adb push "$SRC" "$D/initrd.cpio.gz" 2>&1|tail -1
DS=$(adb shell "sha256sum $D/initrd.cpio.gz 2>/dev/null|cut -c1-16"|tr -d '\r'); HS=$(sha256sum "$SRC"|cut -c1-16)
echo "dev=$DS src=$HS"; [ "$DS" = "$HS" ] || { echo "SHA MISMATCH"; exit 1; }
adb shell rm -f /data/local/tmp/r73-kmsg.txt 2>/dev/null
# 2026-12-15: r73k* tags carry modules of the rebuilt kernel and need kimg/<tag>.Image; every other tag boots the original Image.boot
KI=$W/kimg/${TAG%-1}.Image; KARG=
case "$TAG" in r73k*)
  [ -s "$KI" ] || { echo "NO KERNEL $KI -> abort"; exit 1; }
  adb push "$KI" "$D/Image.k" 2>&1|tail -1
  KD=$(adb shell "sha256sum $D/Image.k|cut -c1-16"|tr -d '\r'); KH=$(sha256sum "$KI"|cut -c1-16)
  echo "kernel dev=$KD src=$KH"; [ "$KD" = "$KH" ] || { echo "KERNEL SHA MISMATCH"; exit 1; }
  KARG=Image.k;;
esac
# 2026-12-14: stock left Wi-Fi connected; the WLAN chip keeps DMAing rx buffers
# into stock-owned pages that R73 reuses (random keystore2/init crashes, TZ hang).
# Turn Wi-Fi and Bluetooth off before exec; restored after recovery.
WIFI0=$(adb shell settings get global wifi_on 2>/dev/null|tr -d '\r'); BT0=$(adb shell settings get global bluetooth_on 2>/dev/null|tr -d '\r')
if [ "${RADIOOFF:-1}" = 1 ]; then
  adb shell 'cmd wifi set-wifi-enabled disabled; cmd bluetooth_manager disable' >/dev/null 2>&1
  for i in $(seq 1 20); do w=$(adb shell 'ip link show wlan0 2>/dev/null | grep -c "state UP"'|tr -d '\r'); [ "${w:-0}" = 0 ] && break; sleep 1; done
  sleep 5
  echo "radios: wifi_was=$WIFI0 bt_was=$BT0 now wifi=$(adb shell settings get global wifi_on|tr -d '\r') bt=$(adb shell settings get global bluetooth_on|tr -d '\r') wlan0_up=${w:-?}"
  echo "stockdisp: $(adb shell 'dumpsys power | grep -o "mWakefulness=[A-Za-z]*"; echo bl=$(cat /sys/class/backlight/panel0-backlight/brightness)' 2>/dev/null | tr -d '\r' | tr '\n' ' ')"
fi
adb shell "for o in 72 80 88 96 104 112 120; do dd if=/dev/zero of=$N bs=1 seek=\$o count=8 2>/dev/null; done"
OLD=$(adb shell cat /proc/sys/kernel/random/boot_id 2>/dev/null|tr -d '\r')
# R73z38: optional (WAKE=1) wake of the stock display before handoff. Default off: r73z38 woke it and the still-busy GPU faulted on its SMMU during msm_kgsl load (BUG in arm_smmu_context_fault).
# R73z40: make sure the stock display is off (and the GPU idle) before the handoff:
# r73z38/z39 handed off with the screen on and the GPU faulted on its SMMU while
# msm_kgsl loaded. Default on; SLEEPDISP=0 leaves the display as it is.
if [ "${SLEEPDISP:-1}" = 1 ] && [ "${WAKE:-0}" != 1 ]; then
  if adb shell 'dumpsys power | grep -q "mWakefulness=Awake"' 2>/dev/null; then
    adb shell 'input keyevent 223' >/dev/null 2>&1; sleep ${SLEEPWAIT:-20}
  fi
  echo "sleepdisp: $(adb shell 'dumpsys power | grep -o "mWakefulness=[A-Za-z]*"; echo bl=$(cat /sys/class/backlight/panel0-backlight/brightness)' 2>/dev/null | tr -d '\r' | tr '\n' ' ')"
fi
if [ "${WAKE:-0}" = 1 ]; then
  adb shell 'input keyevent 224' >/dev/null 2>&1; sleep 2
  echo "wake: $(adb shell 'dumpsys power | grep -o "mWakefulness=[A-Za-z]*"; echo bl=$(cat /sys/class/backlight/panel0-backlight/brightness)' 2>/dev/null | tr -d '\r' | tr '\n' ' ')"
fi
adb shell "cd $D && sh ./run_repin.sh" >/dev/null 2>&1
if [ -n "$KARG" ]; then PREP="Q3S_DIR=$D sh ./prepare.sh --image $KARG"; else PREP="sh ./run_prepare.sh"; fi
adb shell "cd $D && $PREP" 2>&1|grep -E 'READY|loaded=1'|tr -d '\r'
T0=$(date +%s); TS0=$(date '+%Y-%m-%d %H:%M:%S'); echo "exec@$(date '+%H:%M:%S')"
: > "$CAP"
(
  end=$(( $(date +%s) + ${HOLD:-720} - 120 ))
  while [ $(date +%s) -lt $end ]; do
    if lsusb 2>/dev/null | grep -qi "2833:5013"; then
      echo "SEEN_5013 +$(( $(date +%s)-T0 ))s" >> "$CAP"; sleep 2
      for t in /dev/ttyACM*; do
        if [ -c "$t" ] && [ "$(cat /sys/class/tty/${t##*/}/device/bInterfaceNumber 2>/dev/null)" = 00 ]; then # r73z55 起 02/04 是终端口
          echo "--- READ $t +$(( $(date +%s)-T0 ))s ---" >> "$CAP"
          ce=$(( $(date +%s) + ${HOLD:-720} - 150 )) # ModemManager 会独占新串口约 30s(EBUSY)：重试到能打开为止
          while [ -c "$t" ] && [ $(date +%s) -lt $ce ]; do
            timeout $(( ce - $(date +%s) )) cat "$t" >> "$CAP" 2>/dev/null; sleep 0.3
          done
          echo "--- END $t +$(( $(date +%s)-T0 ))s ---" >> "$CAP"; sync
          break
        fi
      done
      break
    fi
    sleep 2
  done
) &
WPID=$!
if [ "${TZSTOP:-0}" = 1 ]; then
  # 停掉 stock 上持有 QTEE 对象的服务，让 stock 内核释放它们在 TZ 里的注册(listener 等),
  # 否则 R73 上的 qseecomd 注册同 ID listener 会一直 BUSY。客户端先停,qseecomd 最后停。
  timeout 25 adb shell 'for s in vendor.oculus.hardware.attestation-service vendor.oculus.devicecert-hal-1-0 vendor.oculus.hardware.sensorlock-service gatekeeper-1-0 vendor.keymint-qti; do setprop ctl.stop $s; done
    for i in $(seq 1 50); do pidof android.hardware.security.keymint-service-qti android.hardware.gatekeeper@1.0-service-qti vendor.oculus.hardware.attestation-service vendor.oculus.hardware.devicecert@1.0-service vendor.oculus.hardware.sensorlock@1.0-service.anorak >/dev/null || break; sleep 0.1; done
    grep -q "^sensorlock " /proc/modules && { rmmod sensorlock; echo "tzstop: rmmod sensorlock rc=$?"; }
    setprop ctl.stop vendor.qseecomd
    for i in $(seq 1 50); do pidof qseecomd >/dev/null || break; sleep 0.1; done
    sleep 1; left=""; for s in vendor.qseecomd vendor.keymint-qti gatekeeper-1-0 vendor.oculus.hardware.attestation-service vendor.oculus.devicecert-hal-1-0 vendor.oculus.hardware.sensorlock-service; do left="$left $s=$(getprop init.svc.$s)"; done
    echo "tzstop:$left"; pidof qseecomd >/dev/null && echo "tzstop: qseecomd still alive"' | tr -d '\r'
fi
if [ "${DSPSTOP:-0}" = 1 ]; then
  # R73z46: shut ADSP/CDSP down cleanly on stock (PAS shutdown via its own
  # remoteproc) so R73 can cold-boot them, instead of handing over DSPs that keep
  # running with stock's state (and possibly DMA into memory R73 reuses).
  timeout 40 adb shell 'for want in cdsp adsp; do for r in /sys/class/remoteproc/remoteproc*; do case "$(cat $r/name)" in *remoteproc-$want) [ "$(cat $r/state)" = running ] && echo stop > $r/state; for i in $(seq 1 100); do [ "$(cat $r/state)" = offline ] && break; sleep 0.1; done;; esac; done; done
    st=""; for r in /sys/class/remoteproc/remoteproc*; do st="$st $(cat $r/name | sed s/.*remoteproc-//)=$(cat $r/state)"; done; echo "dspstop:$st"' | tr -d '\r'
fi
if [ "${WLANSTOP:-0}" = 1 ]; then
  # R73z48: WLAN firmware keeps running over PCIe/MHI on stock even with wifi
  # off, DMAing through stock's SMMU page tables into memory R73 reuses.
  # Unloading wlan.ko makes cnss2 power the chip down (MHI off, link suspend).
  timeout 40 adb shell 'rc=x; grep -q "^wlan " /proc/modules && { rmmod wlan; rc=$?; }; sleep 1
    m=$(ls /sys/bus/mhi/devices 2>/dev/null | tr "\n" " "); w=$(grep -c "^wlan " /proc/modules); echo "wlanstop: rc=$rc wlan_loaded=$w mhi=[$m]"' | tr -d '\r'
fi
# R73z74: the radio is off now; put the saved setting back so that R73 comes up with Bluetooth as the user left it
[ "${BT0:-0}" != 0 ] && adb shell "settings put global bluetooth_on $BT0" >/dev/null 2>&1
timeout 20 adb shell "cd $D && (setsid nohup sh ./pre_exec_glue_unbind.sh </dev/null >/dev/null 2>&1 &) ; sleep 1; echo launched" | tr -d '\r'
sleep 15
echo "exec returned +$(( $(date +%s)-T0 ))s"
rec=0
while :; do
  el=$(( $(date +%s)-T0 )); [ $el -gt ${HOLD:-720} ] && { echo "GAVE_UP +${el}s"; break; }
  if timeout 6 adb shell true 2>/dev/null; then
    bid=$(timeout 6 adb shell cat /proc/sys/kernel/random/boot_id 2>/dev/null|tr -d '\r')
    [ -n "$bid" ] && [ "$bid" != "$OLD" ] && { echo "RECOVERED +${el}s uname=$(timeout 6 adb shell uname -r 2>/dev/null|tr -d '\r')"; rec=$el; break; }
  fi; sleep 3
done
echo "=== RECOVERY=${rec}s ==="
sleep 2; kill $WPID 2>/dev/null; pkill -f "cat /dev/ttyACM" 2>/dev/null
echo "--- host journal (USB) ---"
journalctl -k --since "$TS0" --no-pager 2>/dev/null | grep -iE 'usb 2-1|2833|cdc_acm|ttyACM' | grep -vi serial | sed -E 's/^.*kernel: //' | head -20
echo "--- host capture: $(wc -c < "$CAP") bytes ---"
echo "--- re-root ---"; rt
echo "battery after: $(bat)"
if [ "${RADIOOFF:-1}" = 1 ]; then
  [ "$WIFI0" = 1 ] && adb shell cmd wifi set-wifi-enabled enabled >/dev/null 2>&1
  [ "$BT0" = 1 ] && adb shell cmd bluetooth_manager enable >/dev/null 2>&1
  echo "radios restored: wifi=$(adb shell settings get global wifi_on|tr -d '\r') bt=$(adb shell settings get global bluetooth_on|tr -d '\r')"
fi
echo "TXT48: $(asc 72 24)"; echo "TXT60: $(asc 96 8)"; echo "TXT68: $(asc 104 24)"; echo "HB: $(asc 96 24)"
PF=$W/caps/${TAG}_persist.txt
if adb pull /data/local/tmp/r73-kmsg.txt "$PF.raw" >/dev/null 2>&1; then
  perl -pe 's/\b(?=[0-9A-Z]*[G-Z])[0-9A-Z]{12,}\b/<SERIAL>/g; s/(serialno=)\S+/$1<SERIAL>/g' "$PF.raw" > "$PF"; rm -f "$PF.raw"
  adb shell rm -f /data/local/tmp/r73-kmsg.txt 2>/dev/null
  echo "persist: $(wc -l < "$PF") lines, last: $(tail -1 "$PF" | cut -c1-100)"
else echo "persist: none"; fi
echo "--- glue_unbind.log ---"; adb shell "cat $D/glue_unbind.log" 2>/dev/null | tr -d '\r'
perl -pe 's/\b(?=[0-9A-Z]*[G-Z])[0-9A-Z]{12,}\b/<SERIAL>/g; s/(serialno=)\S+/$1<SERIAL>/g' "$CAP" | tr -d '\r' > /home/user/r73-lab-claude-review/r73-logs/r73-obs-android-${TAG}.txt
echo "=== DONE ==="
