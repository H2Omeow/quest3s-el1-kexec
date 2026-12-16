# 上机指南

这份文档讲怎么在一台 Quest 3S 上实际操作。它分两部分：

- **第一部分：四级上机。** 用一个很小的 initramfs 证明内核能换过去。前三级可逆。
- **第二部分：启动安卓。** 真机上跑通的那套做法，步骤多得多。

每一级证明了什么、什么情况下不该往下走，见 [DEVICE_LADDER.md](../DEVICE_LADDER.md)。
命令和参数的完整列表在 [README.md](../README.md)。

## 开始之前

- **设备和固件。** 仓库里的模块按 `5.10.240-g9cb2f620a9a8` 这一版原厂内核的 ABI 编译。
  先看 `adb shell uname -r`，不一样就不能直接用，见 README 的“设备 ABI 工具”。
- **root。** 所有步骤都要 root。设备上的 root 不持久，每次重启后要重新取得。本仓库不
  提供取得 root 的办法。
- **电量。** 一次失败的切换会让设备重启一轮。连续实验很耗电，接在电脑 USB 口上时目标
  内核下是净掉电的。电量低于一半就先充电。
- **会发生的最坏情况。** 四级上机不写任何分区，最坏是长按电源键重启。启动安卓的路线
  不一样，目标内核上跑的是真正的安卓，见第二部分的“安全底线”。

---

# 第一部分：四级上机

## 1. 准备文件

| 文件 | 来源 | 说明 |
| --- | --- | --- |
| `quest_el1_kexec.ko` | 本仓库 `Device-ABI module build` | 按设备的配置、符号表和 clang r450784e 编译 |
| `quest-el1` | 本仓库 `Host checks` 的 `quest-el1-aarch64` | 静态 aarch64 工具 |
| `initramfs.cpio.gz` | 同上 | 首启 `/init`：写几行日志，等几秒，重启 |
| `Image.el1` | 内核仓库 `Handoff target build` | 目标内核 `5.10.240-va48-H2O` |
| `bringup.sh` | 本仓库 `scripts/bringup.sh` | 设备端分级脚本 |

打成一个目录：

```bash
python3 scripts/device-package.py --out out/device \
    --module dist/quest_el1_kexec.ko --tool build/bin/quest-el1-aarch64 \
    --image Image.el1 --initramfs build/bin/handoff-initramfs.cpio.gz \
    --kernel-release out/include/config/kernel.release
```

它会顺便生成 `manifest.json` 和 `SHA256SUMS`。推到设备后核对一遍校验值，传坏的镜像
会让后面的现象完全无法解释。

```bash
adb push out/device/. /data/local/tmp/q3s/
adb shell su -c 'chmod 755 /data/local/tmp/q3s/quest-el1 /data/local/tmp/q3s/bringup.sh'
adb shell 'cd /data/local/tmp/q3s && sha256sum -c SHA256SUMS'
```

## 2. 第一级：只读事实

```bash
adb shell su -c 'sh /data/local/tmp/q3s/bringup.sh stage1'
adb pull /data/local/tmp/q3s/report.txt
adb pull /data/local/tmp/q3s/bringup.log
```

脚本加载模块（默认带 `allow_tee=1 stop_remoteprocs=pas`）、把 `/dev/quest_el1` 的内容
存成 `report.txt`、生成 `runtime.dtb`。这一级不改变设备的任何状态。

逐行核对报告：

| 报告行 | 期望 | 不符时 |
| --- | --- | --- |
| `current_el 1`、`arch_check 0` | 是 | 不在 EL1 或页表格式不符，这个项目不适用 |
| `cpus online N possible M` | 都列出来 | 从核下不了线就切换不了 |
| `watchdog ...` | 每个可用的看门狗节点都有绑定的驱动 | 预检会拒绝，需要先支持那个驱动 |
| `gh-watchdog status enabled=1` | 能读到 | 读不到说明 Gunyah 看门狗的调用不通，没法确认关掉了 |
| `driver qseecom/smcinvoke/shared_memory_bridge ... bound=` | 记下来 | 有绑定时必须带 `allow_tee=1` |
| `rproc ...` | 列出 adsp、cdsp 等的名字、状态、父驱动 | 决定 `stop_remoteprocs` 填什么 |
| `rmem NAME BASE SIZE` | 40 多行 | `rmem_unavailable` 时没法钉住动态保留区 |
| `secure_summary ranges=` | 记下来 | `overflow` 时工具会拒绝使用这份报告 |
| 最后一行 `end` | 是 | 报告被截断，重读 `/dev/quest_el1` |

## 3. 第二级：规划并装载

```bash
adb shell su -c 'sh /data/local/tmp/q3s/bringup.sh stage2'
```

`plan` 用实时的 `/proc/iomem`、报告和运行时设备树复核每一个地址，只打印不动手；
`load` 用完全相同的参数真正搬运，并逐段校验。这一级结束时镜像已经在内存里，正在运行
的内核没有受影响，`quest-el1 unload` 可以撤销。

脚本的默认地址：

| 用途 | 环境变量 | 默认 |
| --- | --- | --- |
| 内核 | `KERNEL_BASE` | `0xa8000000` |
| initrd | `INITRD_ADDR` | `0xaca00000` |
| 设备树 | `DTB_ADDR` | `0xacc00000` |

这套默认值只适合那个很小的 initramfs。内核镜像有 30 多 MB，initrd 一大就会压到设备树
上。改地址时记住三条约束，`plan` 会替你检查：内核基址按 2 MiB 对齐；设备树所在的整个
2 MiB 块里不能有保留区；所有东西都要落在同一个 1 GiB 对齐的 32 GiB 窗口里。

```bash
adb shell su -c 'KERNEL_BASE=0x98000000 INITRD_ADDR=0x93000000 DTB_ADDR=0x96000000 \
                 sh /data/local/tmp/q3s/bringup.sh stage2'
```

其他可以用环境变量改的：`IMAGE`、`INITRD`、`DTB`、`ALLOW_TEE`（默认 1）、
`REMOTE_PROCS`（默认 `pas`，`none` 表示不停）、`DISABLE_QSEECOM`（默认 1，在目标
设备树里关掉 qseecom 节点）。

`plan` 报冲突时，它打印的区间就是唯一要改的东西。不要绕过它。

## 4. 第三级：可逆演练

```bash
adb shell su -c 'sh /data/local/tmp/q3s/bringup.sh stage3'      # = rehearse --steps copy
```

`copy` 用切换时真正要执行的那段重定位代码，在关掉 MMU 的状态下把已装载镜像的每一页
复制到临时页，逐页核对，然后恢复 MMU 返回。它验证的就是切换最后一步的代码和描述符链，
只是目的地换成了临时页。

想多验证几项可以单独跑：

```bash
adb shell su -c '/data/local/tmp/q3s/quest-el1 rehearse --steps watchdog,cpus,mmu,copy'
```

| 步骤 | 做什么 | 副作用 |
| --- | --- | --- |
| `watchdog` | 按切换时相同的方式停看门狗、读回确认，然后恢复。不做安全看门狗的停用，那一步撤销不了 | 无 |
| `cpus` | 下线全部从核，确认只剩一个，再全部上线 | 短暂卡顿 |
| `mmu` | 装恒等映射，关 MMU 复制一个测试页，再恢复 | 无 |
| `copy` | 见上 | 无 |
| `rproc` | 停掉并重启 `stop_remoteprocs` 指定的远程处理器 | 期间音频和传感器中断，只在确定要用这个参数时跑 |

演练时看门狗是开着的。万一关 MMU 的往返卡死，看门狗会让设备重启，这属于能恢复的失败。
每一步的结果写在下一次报告的 `rehearse` 行里。

## 5. 第四级：切换

先决定用什么证据。设备没有串口，`exec` 之后电脑上只能看到设备从 USB 上消失。推荐给
模块配上 SDAM 面包屑再走这一级。`bringup.sh` 不会加这两个参数，所以要自己加载模块：

```bash
adb shell su -c 'rmmod quest_el1_kexec' 2>/dev/null
adb shell su -c 'insmod /data/local/tmp/q3s/quest_el1_kexec.ko allow_tee=1 stop_remoteprocs=pas \
    sdam_node=/soc/qcom,spmi@c42d000/qcom,pmk8550@0/sdam@7100 sdam_offset=0x6d'
adb shell su -c 'sh /data/local/tmp/q3s/bringup.sh stage2'
adb shell su -c 'sh /data/local/tmp/q3s/bringup.sh stage4'
```

（模块已经在的时候，`stage1` 会跳过加载，所以先卸掉再按自己的参数加载。重新加载以后
之前装载的镜像没了，要重跑第二级。）

`exec` 不会返回。首启 `/init` 写完日志后会自己重启，设备回到原厂系统。然后：

```bash
adb shell su -c 'dd if=/sys/bus/nvmem/devices/spmi_sdamN/nvmem bs=1 skip=$((0x6d)) count=8 2>/dev/null | xxd'
```

`spmi_sdamN` 是 `sdam@7100` 对应的那个 nvmem 设备，在 `/sys/bus/nvmem/devices/` 里按
`of_node` 找。前四个字节是 `Q3K1`，第五个字节是阶段码：

| 阶段码 | 含义 |
| --- | --- |
| `0x21` | 走到了最终跳转。目标内核有没有起来，要靠目标自己的手段确认 |
| `0x10` | 模块加载了，但没走到跳转。切换在原厂这一侧就停了 |
| 不是 `Q3K1` | 面包屑没写进去，检查节点路径和偏移 |

这条最小路线到此为止：它能证明跳转发生了，不能证明目标内核跑到了用户态。后者需要
目标内核自己把日志送出来，也就是第二部分的内容。

## 6. 排查顺序

按代价从低到高：

1. 报告和预期不符：模块或 ABI 的问题，不要进第二级。
2. `plan` 报地址冲突：只改地址，重跑第二级。
3. `load` 报 `EBUSY`/`EINVAL`：模块一侧复查时发现冲突，看 `plan` 打印的区间。
4. `rehearse --steps copy` 失败：重定位路径有问题，**不要**进第四级。
5. 切换后 SDAM 停在 `0x10`：加上 `trace_path=<文件> skip_storage_shutdown=1` 重来一次，
   看检查点文件停在哪一行；再单独跑 `rehearse --steps watchdog,cpus`。
6. 切换后 SDAM 是 `0x21` 但目标没有动静：问题在目标内核一侧。

---

# 第二部分：启动安卓

把目标换成安卓的 initrd 以后，要处理的就不只是“跳过去”了：原厂内核留下了一堆还在
运行的硬件，目标内核得接手它们。这一部分描述真机上用的流程。电脑端的完整脚本是
[`lab/r73/host/run_handoff.sh`](../lab/r73/host/run_handoff.sh)，这里解释它每一步在
做什么、为什么。

## 7. 需要的东西

| 东西 | 说明 |
| --- | --- |
| 目标内核 `Image` | 内核仓库 `handoff/r73` 分支，带各驱动的接手模式 |
| initrd | 原厂的安卓 initrd 改出来的：`/init` 换成观察者（`lab/r73/observer`），模块换成和目标内核一起编的那套，再加一个阶段脚本。改 initrd 的工具在 `lab/r73/initrd-tools` |
| `runtime.dtb` | 第一级生成的那份，再把 `linux,cma` 改成固定地址（见下） |
| `bootargs.txt` | 原厂的启动参数加上交接开关。它含本机的序列号等信息，每台设备自己生成 |
| 模块和工具 | 和第一部分相同 |

## 8. 一次交接的步骤

电脑端按这个顺序做：

1. **取得 root，检查电量。** 低于阈值直接中止（`MINBAT`，默认 50）。
2. **推 initrd，核对校验值。**
3. **关 Wi-Fi 和蓝牙，等接口真的下线。** 必须在装载之前做。WLAN 芯片会继续往原厂内核
   的接收缓冲里做 DMA，而那些页会被目标内核复用，表现是目标内核里随机进程崩溃。
4. **清掉 SDAM 里上一次的记录。**
5. **让屏幕熄灭，等一会儿。** 亮屏交接时 GPU 还在工作，目标内核加载显卡驱动时会在 SMMU
   上出错。
6. **设备端准备**（一个脚本完成）：
   - 核对运行环境就是预期的那个内核和那几个驱动；
   - 把存储控制器钉在活动状态：关时钟门控、关自动休眠、电源控制设为常开，然后做一次
     直接读确认它是醒的；
   - 加载模块，读报告；
   - 把报告里所有继承的保留池逐个核对地址和大小，全部加上 `--reserve` 和 `--nomap`；
   - `plan`，`load`，确认 `status` 是 `loaded=1`。
7. **电脑端开始等串口。** 目标内核起来后会出现一个新的 USB 设备和 `ttyACM`。
8. **在原厂侧把还在工作的东西停干净。** 三个开关，`run_handoff.sh` 里默认关，实际启动
   安卓时三个都开着（`next_run.sh` 就是这么调用的）：
   - `TZSTOP=1`：停掉持有安全世界对象的服务，最后停 `qseecomd`。不停的话目标内核里的
     `qseecomd` 注册同样的监听器会一直报忙（见 [TEE_HANDOFF.md](../TEE_HANDOFF.md)）。
   - `DSPSTOP=1`：通过原厂自己的 remoteproc 接口把 ADSP、CDSP 正常关掉，目标内核再冷启动
     它们。
   - `WLANSTOP=1`：卸载 `wlan` 模块，让 WLAN 芯片真正断电。只关 Wi-Fi 开关，固件还在跑。
9. **设备端后台执行**：解绑 `msm-dwc3`，然后 `quest-el1 exec --yes`。必须脱离 adb 会话
   执行，因为 USB 马上就没了；失败时脚本自己重新绑定并重启。
10. **等设备回到原厂系统**（看 `boot_id` 变了），重新取得 root，恢复无线设置，读 SDAM，
    拉回日志。

模块参数和 `quest-el1` 的参数见 README 第 4 节。

## 9. 几个不明显的要点

**为什么要解绑 USB 控制器。** 原厂内核里 USB 控制器的流 ID 在 SMMU 上是活动的。目标
内核的 SMMU 驱动会把所有活动的流“认下来”并保持原样，USB 驱动就拿不到正常的 DMA 域，
控制器能在总线上应答，但数据写不进内存，电脑端表现为枚举超时。切换前解绑，那条流就
释放了，目标内核按正常路径重新建立它。

**为什么要改 `linux,cma`。** 上面第 6 步把所有继承的可复用池都封掉了，包括默认 CMA。
目标内核没有默认 CMA，一个早期的 DMA 辅助设备就 probe 不了，SMMU 驱动跟着永远等不到
依赖。在设备树里给 `linux,cma` 一个固定的、没人用的区间就行，实验里是 `0xa8000000`
起 32 MB。

**为什么要删 `interconnects` 属性。** 互连驱动起来得晚，而且它一起来就会改总线投票。
USB、存储、SMMU 这几样要在它之前工作，所以在目标设备树里把它们的 `interconnects`
删掉，让它们沿用原厂留下的投票。

**deadman。** 目标内核里的 `quest_handoff` 驱动带一个倒计时，由启动参数
`quest_handoff.deadman=<秒>` 设定，到点就重启。观察者在每个阶段续期。它保证了一件事：
目标内核不管卡在哪里，设备最后都会自己回到原厂系统。要主动回去：

```sh
sync; echo 3 > /sys/module/quest_handoff/parameters/deadman
```

## 10. 安全底线

目标内核上跑的是真正的安卓，它有能力写分区。安卓在安装存储密钥失败时会往 misc 分区写
一条“提示并清除数据”的指令，然后重启进 recovery。为了让这件事不可能发生，带安卓启动
的 initrd **必须**同时具备：

- 观察者在启动早期把 misc 分区设成只读，并在限定时间内确认；确认不了就把 deadman 缩到
  1 秒。
- `qcom-reboot-reason` 的 `handoff_safe_reboot`：任何重启、关机都变成一次不带原因的
  普通重启，直接回原厂系统。

少了任何一项都不要启动安卓。

## 11. 怎么看结果

| 看到什么 | 说明 |
| --- | --- |
| 电脑上出现 `ttyACM`，有内核日志流出来 | 目标内核起来了，观察者在工作。后面的问题都从这份日志里找 |
| 没有串口，SDAM 是 `0x21`，观察者的阶段码停在某一步 | 目标内核起来了但没走到建串口。阶段码说明停在哪 |
| SDAM 里有 `PN ...`、`RB ...` 或 `RS ...` 开头的文字 | 目标内核 panic（`PN` 加信息）、被某个进程要求重启（`RB` 加进程名和命令）、或走了紧急重启（`RS`，deadman 到点就是这个） |
| SDAM 停在 `0x10` | 没跳出去，回第 6 节 |
| 串口日志在某一行之后突然停住，十来秒后设备回原厂 | 整机硬挂。通常是碰了没上电或没开时钟的寄存器。用心跳（`hb_ms`）确认最后的存活时刻 |

目标内核起来之后的各种具体问题和已知缺陷，见 [lab/r73/README.md](../lab/r73/README.md)。
