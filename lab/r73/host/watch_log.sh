#!/bin/bash
# 实时跟踪最新一轮 R73 串口日志(caps/*_cap.txt)，新一轮开始时自动切换。
# 过滤/着色/重复折叠见 watch_filter.pl：红=错误级(<0-3>)，绿=R73/R70/R61 标记，黄=init 关键阶段。
C=/home/user/r73-lab-claude-review/r73-work/caps
cur=""; pid=""
trap '[ -n "$pid" ] && kill -- -$pid 2>/dev/null; exit' INT TERM
while :; do
  new=$(ls -t $C/*_cap.txt 2>/dev/null | head -1)
  if [ -n "$new" ] && [ "$new" != "$cur" ]; then
    [ -n "$pid" ] && kill -- -$pid 2>/dev/null
    cur=$new
    printf '\n\033[1;36m===== 跟踪 %s =====\033[0m\n' "$(basename "$cur")"
    setsid bash -c "tail -n +1 -F '$cur' 2>/dev/null | perl /home/user/r73-lab-claude-review/r73-work/watch_filter.pl" &
    pid=$!
  fi
  sleep 2
done
