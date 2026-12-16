#!/system/bin/sh
# 给 VR 让路: 容器进程移出 top-app，只用 0-4 号核心、低 CPU 份额。可重复运行；重启后失效。
# 新开的 droidspaces run/enter 会话不会自动进组，需要再运行一次。
for t in cpuset cpuctl; do [ -d /dev/$t/arch ] || mkdir /dev/$t/arch; done
cat /dev/cpuset/foreground/mems > /dev/cpuset/arch/mems; echo 0-4 > /dev/cpuset/arch/cpus; echo 384 > /dev/cpuctl/arch/cpu.shares
n=0; for r in 1 2; do for f in $(find /sys/fs/cgroup/droidspaces/arch -name cgroup.procs); do for p in $(cat $f 2>/dev/null); do
  echo $p > /dev/cpuset/arch/cgroup.procs 2>/dev/null && echo $p > /dev/cpuctl/arch/cgroup.procs 2>/dev/null && n=$((n+1)); done; done; done
echo "已调整 $((n/2)) 个进程: 核心 $(cat /dev/cpuset/arch/cpus)，份额 $(cat /dev/cpuctl/arch/cpu.shares)"
