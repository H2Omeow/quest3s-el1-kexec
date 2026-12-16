#!/bin/bash
# usage: run_z.sh <tag>   (initrd.cpio.gz.<tag> -> caps/<tag>-1_*)
W=/home/user/r73-lab-claude-review/r73-work; cd $W; T=$1
export ANDROID_SERIAL=$(adb devices -l | awk '/model:Quest_3S/{print $1}'); [ -n "$ANDROID_SERIAL" ] || { echo NO_QUEST; exit 1; }
bash ./run_handoff.sh $W/initrd.cpio.gz.$T $T-1 > $W/caps/$T-1_run.log 2>&1; grep -E "radios|stockdisp|wake:|sleepdisp:|persist:|battery|BATTERY|dev=|exec@|exec:|RECOVER|capture|TXT|HB:|root|tzstop|dspstop|wlanstop" $W/caps/$T-1_run.log
K=$W/caps/$T-1_clean.txt; tr -d '\r' < $W/caps/$T-1_cap.txt | grep -v '^$' > $K
echo "== sepol/guard"; grep -E 'R73_SEPOL applied|R70_GUARD|R70_MODULES|R70_STOCK|R73_LC (connected|waiting|cmd)' $K | cut -c1-170 | head -24
echo "== qmp/crypto"; grep -E "R73_OOPS|R73_SAFE_REBOOT (event|breadcrumb)|R73_SDE|R73_KGSL|takeover reuses|taken over|splash memory|kms hw init failed|sde_kms_mmu_init|R73_REMOTE|R70_REMOTE|processing action \\((boot|nonencrypted)\\)|starting service .(installd|surfaceflinger|vendor.hwcomposer[^ ]*|bootanim)|R73_CLOEXEC|Not allowlisted|system_server|R73_MISC_RO|R73_SAFE_REBOOT|R70_DATA|R70_INSTALLKEY|enablefilecrypto|init_user0|fscrypt|reboot_into_recovery|Rebooting into recovery|R73_QMP|tmecom|qti_hwkm|R70 crypto stop|ICE init|Mounting metadata-encrypted|dm-default-key|R70_GUARD (PASS|FAIL).*data|init: processing action \\((post-fs-data|zygote-start|boot)\\)" $K | cut -c1-230 | head -80
echo "== vold diag"; grep -E "R73_VOLD.*(replica|probe root=self pid=[0-9]+ ns)" $K | cut -c1-260 | head -30
echo "== ptrace avc"; grep -E 'avc:.*sys_ptrace' $K | cut -c1-220 | head -5
echo "== actions"; grep -E 'init: processing action \((late-fs|post-fs-data|zygote-start|early-boot|boot|nonencrypted|load_persist_props_action|firmware_mounts_complete)' $K | cut -c1-150 | head -12
echo "== stall"; grep -E 'R73_STALL r1 (idle|pid1 pid=1 (wchan|stack))' $K | sed -E 's/^<[0-9]>\[ *[0-9.]+\] R49 t_ms=[0-9]+ //' | cut -c1-150 | head -4
echo "== LC count"; grep -c ' LC ' $K
echo "== LC tee/keymint/vold"; grep -E ' LC ' $K | grep -iE 'qsee|keymint|vold|tee|mink|smci|crypt|keystore|gatekeeper|fs_mgr|apexd|FATAL|F/' | cut -c1-230 | head -45
echo "== tail"; tail -4 $K | cut -c1-170
