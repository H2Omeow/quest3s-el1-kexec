# 设备端准备脚本（payload）

切换器在电脑上跑，但真正把设备交接给目标内核的最后几步是在**设备上**跑的。
这些脚本放在设备的 `/data/local/tmp/q3s/audit-r73-acm-1/`（即 `run_handoff.sh` 里的 `$D`），
**不在本仓库里**，原因是它们内嵌了本机的启动参数（含设备序列号）、各分区的校验值，
以及一个随这轮实验一起用的小工具。这里只写清楚它们各自要做成什么样，照着可以自己写一份；
`run_handoff.sh` 和内核仓库 `handoff/r73` 分支里相应的改动是最权威的参照。

## `run_handoff.sh` 会按顺序调用它们

| 调用 | 脚本 | 要做的事 |
| --- | --- | --- |
| `cd $D && sh ./run_repin.sh` | `run_repin.sh` | 交接前把用到的物理内存区域钉住 / 复位到已知状态 |
| 原厂内核标签：`cd $D && sh ./run_prepare.sh` | `run_prepare.sh` | 用原厂 `Image.boot` 装载 kexec，打印 `READY` 或 `loaded=1` |
| 自编内核标签：`cd $D && Q3S_DIR=$D sh ./prepare.sh --image Image.k` | `prepare.sh` | 用推上来的 `Image.k` 装载 kexec，同上 |
| `cd $D && (setsid nohup sh ./pre_exec_glue_unbind.sh …)` | `pre_exec_glue_unbind.sh` | 先解绑 msm-dwc3 的 USB glue（否则目标内核抢不到 USB 控制器建串口），再执行 kexec 跳转；过程写 `glue_unbind.log` |

设备上还要有：原厂内核镜像 `Image.boot`（原厂标签用）、设备树，以及被 `run_handoff.sh`
推上来的 `initrd.cpio.gz`（和自编内核标签的 `Image.k`）。

## 必须自己填的东西

- **设备序列号**：装载 kexec 时拼的内核命令行里有 `androidboot.serialno=<你的序列号>` 一类的项。
  自己写 payload 时把序列号填成**你自己设备的**。本仓库任何公开内容里都不出现真实序列号。
- **各分区 / 镜像的校验值**：prepare 脚本里对镜像做的完整性校验要用你自己构建出来的值。
- **保留内存布局、SMMU 的 SID、模块加载顺序**：这些对着 `handoff/r73` 分支和一个**特定**的
  原厂版本（`5.10.240-g9cb2f620a9a8`，见仓库 `device/`）调过。换机型或换原厂版本几乎一定起不来。

## 两道保险（每个带安卓的 initrd 都要有）

见仓库 `docs/BRINGUP.md` 第 10 节：观察者把 misc 分区设成只读；`qcom-reboot-reason` 开着
`handoff_safe_reboot`。少了这两样，一次失败的交接可能需要物理方式才能恢复。
