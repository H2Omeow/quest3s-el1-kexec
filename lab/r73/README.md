# R73 实验目录：在热切换之后把目标内核和安卓带起来

这里收的是 R73 这一轮上机实验用到的全部源码和脚本，原样保留，没有做成产品。
它依赖仓库根目录的热切换模块（`kernel/`）和用户态装载器（`user/quest-el1`）：
那两样负责“从原厂内核跳进目标内核”，这里的东西负责“跳进去之后”。

目标内核是 `5.10.240-va48-H2O`（48 位用户地址空间，源码在
`H2Omeow/oculus-linux-kernel`）。设备是 Quest 3S（Panther）。

## 现状（2026-12-16）

已经做到：

- 热切换后目标内核启动，安卓第一、二阶段走完，系统界面起来，显示、GPU、
  Wi-Fi、头显定位可用；能在 Droidspaces 里跑 Arch Linux 桌面（KDE）。
- R73 运行期间有一条 USB 串口通道（`host/r73_term.py`），能看内核日志、执行
  命令、传小文件。
- 写 `quest_handoff` 的 `deadman` 参数可以随时让设备回到原厂系统。

没做完或已知有问题：

- **显卡挂起**：容器里用 Mesa 的程序在渲染时，GMU 会判定安卓 VR 合成器的
  上下文硬件挂起并复位整块显卡，VR 画面随之卡顿。定位到的现象是：一个 Mesa
  提交执行完，显卡在 `CP_CONTEXT_SWITCH_YIELD` 处切到高优先级队列时没有完成
  切换。原因还没找到。关掉抢占能明显减少次数，不能消除。
- 写 `preemption` 这个 sysfs 节点会让 GMU 重新申请一份上下文切换记录，20 MB
  的全局区放不下，记录的显卡地址变成 0。已在内核里把全局区扩大并加了报错
  （见内核仓库的 `kgsl_iommu.c`）。
- 随机的早期死机：根因是不可执行的坏页，`kmod/r73_xnscan`、`kmod/r73_memwatch`
  是为它写的定位和隔离模块。
- 真休眠没测过；熄屏耗电偏高；声音和麦克风只做了部分验证。
- 设备通过电脑 USB 口供电时，R73 下是净掉电的。

## 目录

| 目录 | 内容 |
| --- | --- |
| `host/` | 电脑端脚本。`run_handoff.sh <initrd> <标签>` 跑一次完整的交接（root、关无线、亮屏、电量闸门、交接、抓串口、回原厂后读 SDAM 面包屑）；`boot_r73.sh <标签>` 是带重试的外层；`r73_term.py` 是 R73 运行期的串口终端；`putfile.py` 经串口传小文件；其余是等待、汇总、过滤日志的小工具 |
| `initrd-tools/` | 改 initrd 的工具：替换/新增条目（保留 bootconfig 尾部）、校验、重新打包、生成 stage 镜像 |
| `observer/` | 观察者 `/init`（`android-init-r73-acm.c`）：预载模块、建 ACM 串口 gadget、转发内核日志、停滞时自动抓栈、运行时用 KernelSU 注入 SELinux 规则、把 misc 分区设成只读，最后 exec 安卓的 `/init` |
| `kmod/` | 为实验写的小模块：`r73_btf`、`r73_compat_config`、`r73_nosuspend`、`r73_memwatch`、`r73_xnscan`、`r73_xtest` |
| `kbuild/` | 重建内核源码树的脚本（`reconstruct_r73src.py`）、构建脚本（`build_r73.sh`）、以及一批给内核模块打补丁的脚本（`patch_*.py`，每个文件开头写了它改什么、为什么） |
| `device/` | 放到设备上跑的脚本：启动 Arch 容器、修定位、显卡挂起的各种对照测试（`burst.sh`、`wsi-test.sh`、`gpu-knob.sh` 等）、桌面改用 CPU 绘制的开关（`soft-desk.sh`） |

## 用之前要知道的

- **路径是占位的。** 脚本里原来写死了作者电脑上的绝对路径，入库时统一换成了
  `/home/user/...` 和 `/media/user/...`。`build_r73.sh` 里的
  `KBUILD_BUILD_USER`/`KBUILD_BUILD_HOST` 也换成了占位值；想让模块和设备上的
  原件逐字节一致，要改回当初构建时的值。
- **这里没有二进制。** initrd、内核镜像、设备树、原厂模块和策略、抓到的日志
  都不在仓库里。原厂的东西要从自己的设备上取。
- **没有提权工具。** `run_handoff.sh` 会调用一个外部的 root 脚本，仓库里不带，
  也不会带。
- **`host/run_handoff.sh` 运行期间不要改它。** bash 是边读边执行的。
- **安全底线**（每个 initrd 都要带）：观察者把 misc 分区设成只读；
  `qcom-reboot-reason` 的 `handoff_safe_reboot` 让任何重启都直接回原厂而不写
  重启原因。少了这两样，安卓在密钥安装失败时会写“提示并清除数据”然后进
  recovery。
- 交接前要关 Wi-Fi 和蓝牙（脚本默认会做）：WLAN 芯片会继续往原厂内核的接收
  缓冲做 DMA，而那些页已经被目标内核复用了。
- 交接前屏幕要亮着（脚本默认会唤醒）：灭屏时交接，显示初始化会硬挂。

## 风险

和仓库根目录 README 的“限制与已知风险”一样，并且更重：这里的脚本会在一台真实
设备上停服务、改 SELinux 策略、解绑 USB 控制器。只在自己的设备上、在清楚后果
的前提下用。
