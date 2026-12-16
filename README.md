# Quest 3S EL1 热切换

在 Quest 3S 的原厂 Linux 内核里加载一个模块，把控制权交给内存中的另一个内核。不写任何
分区，不需要原厂内核带 `CONFIG_KEXEC`，不需要解锁引导程序。设备重启一次就回到原厂系统。

仓库里有三样东西：

| 部分 | 位置 | 作用 |
| --- | --- | --- |
| 内核模块 `quest_el1_kexec.ko` | `kernel/` | 自带 kexec 装载核心、平台收尾（看门狗、从核、远程处理器）和可逆自检 |
| 用户态工具 `quest-el1` | `user/` | 静态 aarch64 程序：读报告、生成运行时设备树、规划地址、装载、触发切换 |
| R73 实验目录 | `lab/r73/` | 切换之后把目标内核和安卓带起来用到的脚本和源码，原样保留 |

## 现状（2026-12-16）

| 项目 | 状态 |
| --- | --- |
| 模块加载、只读报告、运行时设备树 | 真机通过 |
| 地址规划、装载、逐段校验 | 真机通过 |
| 可逆演练（看门狗、从核、MMU、整段复制） | 首跳缺陷修复后没有单独留下演练记录；同一段重定位代码在每次成功的切换里都执行过 |
| 热切换，目标内核启动 | **真机通过**。原厂 `5.10.240-g9cb2f620a9a8` → 目标 `5.10.240-va48-H2O` |
| 目标内核上启动完整安卓 | 真机通过，但要用 `lab/r73` 的整套配方，不是本文第 2 节那条最小路线 |
| 安全世界（TEE）句柄的正式交接协议 | 没有实现。现在的做法是 `allow_tee=1` 放行，切换前在原厂侧停掉持有 TEE 对象的服务 |
| 从 pstore 取回目标内核日志 | **不可用**，见第 3 节 |

2026-11 初的版本在首跳处有一个 BTI 落点缺陷（`br` 跳到了 `BTI c` 入口），表现为没有任何
日志的复位，已在 `823f76c` 修复。此后的上机都基于修复后的模块。

这个仓库只在一台 Quest 3S 上验证过。换固件版本、换设备都要从第一级重新走。

---

## 1. 它怎么工作

1. `insmod quest_el1_kexec.ko`：用 kprobe 取到未导出的内核符号，注册 `/dev/quest_el1`。
2. `quest-el1 report`：读出设备真实状态（异常级别、页表、看门狗、TEE 驱动、远程处理器、
   保留区、被 hypervisor 拿走的安全内存）。
3. `quest-el1 dump-dt`：从 `/proc/device-tree` 生成**运行时**设备树。引导程序留下的
   `boot-fdt` 少了运行期才加进去的内容，不能直接用。
4. `quest-el1 plan` / `load`：用实时的 `/proc/iomem` 校验地址，把 Image、设备树、initrd
   搬进目标物理页并逐段校验。
5. `quest-el1 rehearse --steps copy`：用真实的重定位代码把每一页复制到临时页并核对，
   **不切换**。出问题最多的就是这一段，所以值得先演练。
6. `quest-el1 exec --yes`：按下面的顺序收尾，然后跳进新内核。

`exec` 内部的顺序（`trace_path` 文件里能看到每一步）：

| 步骤 | 失败时 |
| --- | --- |
| 冻结用户进程 | 解冻，返回错误 |
| 复查架构前置条件和已装载的镜像 | 同上 |
| 停远程处理器（`stop_remoteprocs`） | 重启已停的，返回错误 |
| 阻断新的设备 probe，再次核对目标内存没有被占用 | 解除阻断，返回错误 |
| 平台预检：TEE 驱动、看门狗绑定，换上自己的关机回调 | 撤销替换，返回错误 |
| **以下不可返回** | |
| 重启通知链、逐个设备关机（可跳过存储和它的电源轨） | — |
| 确认看门狗确实关掉了 | panic，不跳转 |
| 静默 PCIe，迁移到重启用的 CPU，下线其余 CPU | — |
| 写 SDAM 阶段码 `0x21`，关 MMU，搬运镜像，跳转 | — |

目标内核不经过引导程序和安全固件的冷启动，硬件停在原厂内核留下的状态上。所以切换本身
只是第一步，后面大量的工作是让目标内核里的驱动**接手**一个已经在运行的时钟、电源、
SMMU、显示和 GPU，而不是重新初始化它们。那部分在目标内核仓库和 `lab/r73/kbuild/` 里。

## 2. 最小路线：四级上机

这条路线只证明“内核能换过去”：目标是一个几百 KB 的静态 initramfs，不加载任何模块。
设备端脚本是 [`scripts/bringup.sh`](scripts/bringup.sh)，每一级都可以单独停下。

| 级 | 命令 | 做什么 | 能撤销吗 |
| --- | --- | --- | --- |
| 1 | `bringup.sh stage1` | 加载模块，导出报告，生成运行时设备树 | 能，什么都没改 |
| 2 | `bringup.sh stage2` | 用实时内存布局规划地址，把镜像装进内存 | 能，`quest-el1 unload` |
| 3 | `bringup.sh stage3` | 用真实的重定位代码演练整段复制 | 能，演练完自动恢复 |
| 4 | `bringup.sh stage4` | 切换 | 不能，设备会重启 |

```bash
adb push out/device/. /data/local/tmp/q3s/
adb shell su -c 'sh /data/local/tmp/q3s/bringup.sh stage1'
adb shell su -c 'sh /data/local/tmp/q3s/bringup.sh stage2'
adb shell su -c 'sh /data/local/tmp/q3s/bringup.sh stage3'
adb shell su -c 'sh /data/local/tmp/q3s/bringup.sh stage4'
```

文件从哪来、每一级要核对报告里的哪几行、地址怎么改，在
[docs/BRINGUP.md](docs/BRINGUP.md)。每一级到底证明了什么、什么情况下不该往下走，在
[DEVICE_LADDER.md](DEVICE_LADDER.md)。

> 这条路线的第四级没有留下成功记录：它原本靠 pstore 取证，而 pstore 在这台设备上取不回
> 东西（第 3 节）。真机上跑通热切换用的是第 4 节的配方。想照着本节走第四级，先给模块
> 配上 SDAM 面包屑，`bringup.sh` 目前不会替你加这两个参数。

## 3. 怎么知道切换成功了

设备没有串口，目标内核也没有引导程序给的控制台。能用的观察手段按可靠程度排：

**SDAM 面包屑（最可靠）。** PMIC 里的 SDAM 是常供电的小块内存，重启后内容还在。给模块
加上 `sdam_node` 和 `sdam_offset` 两个参数，它会在加载成功时写阶段码 `0x10`，在最终
跳转前写 `0x21`。每条记录 8 字节：`Q3K1`、阶段码、开机秒数；写完读回，并在内核日志里
打印是否一致。设备回到原厂系统后读这 8 字节，就知道上一次有没有跳出去。实验里用的是：

```text
sdam_node=/soc/qcom,spmi@c42d000/qcom,pmk8550@0/sdam@7100 sdam_offset=0x6d
```

偏移必须 ≥ `0x45`，前面是寄存器。目标内核里的 init 可以在别的 SDAM 上继续写自己的
阶段码（`lab/r73/observer` 用的是 `sdam@8500` 的 `0x48` 之后），回原厂后从
`/sys/bus/nvmem/devices/spmi_sdamN/nvmem` 读。

**目标内核自己的 USB 串口。** 目标内核起来后由 init 建一个 ACM 设备，电脑上出现
`ttyACM`，内核日志实时传出来。这要求切换前在原厂侧解绑 USB 控制器、并让目标内核的
SMMU 正确接手，细节在 [lab/r73/README.md](lab/r73/README.md)。

**电脑端的内核日志。** `journalctl -k` 里能看到设备从总线上消失、重新枚举的时刻，
可以和目标内核的时间线对上。

**`trace_path`。** 模块把 `exec` 路径上的检查点逐条写进这个文件。要它在切换后还能读到，
得配合 `skip_storage_shutdown=1`（不调用存储控制器的关机回调）。它能告诉你原厂这一侧
走到了哪一步，不能证明目标内核起来了。

**pstore 不行。** 早期的文档把重启后的 `/sys/fs/pstore` 当成唯一证据。实测这台设备上
ramoops 的内容过不了一次重启，普通的 `adb reboot` 之后就是空的，所以它既不能证明成功，
也不能证明失败。`handoff-init` 仍然会往 pmsg 写，但不要指望读得回来。

## 4. 启动安卓时实际用的配方

第 2 节的默认值跑不出安卓。下面是 R73 这一轮在真机上用的做法。电脑端
的流程在 [`lab/r73/host/run_handoff.sh`](lab/r73/host/run_handoff.sh)；设备端那份准备脚本
里嵌着本机的启动参数（含序列号）和校验值，没有入库，这里按 2026-11-29 的版本写出它的
骨架，之后各轮实验还在它上面改过细节。

模块参数：

```text
insmod quest_el1_kexec.ko allow_tee=1 stop_remoteprocs=pas \
    trace_path=<目录>/exec.trace skip_storage_shutdown=1 \
    sdam_node=/soc/qcom,spmi@c42d000/qcom,pmk8550@0/sdam@7100 sdam_offset=0x6d
```

规划与装载（`plan` 和 `load` 用完全相同的参数）：

```text
quest-el1 load --image Image --dtb runtime.dtb --initrd initrd.cpio.gz \
    --iomem /proc/iomem --report report.txt --bootargs "$(cat bootargs.txt)" \
    --kernel-base 0x98000000 --initrd-addr 0x93000000 --dtb-addr 0x96000000 \
    --disable /soc/qseecom@c1700000 --disable /soc/mem_dump \
    --delprop /soc/ssusb@a600000:interconnects \
    --delprop /soc/ssusb@a600000:interconnect-names \
    --delprop /soc/ufshc@1d84000:interconnects ...（SMMU 及其各 TBU 节点同理）\
    --reserve <区间> --nomap <区间> ...
```

要点：

- **继承的保留池全部 `--reserve` 加 `--nomap`。** 原厂内核的 CMA 和各个固件池（音频、
  ADSP、WLAN、显示、qseecom 等）里还有硬件在读写，目标内核不能把这些页当普通内存用。
  区间从报告的 `rmem` 行取，装载前逐个核对地址和大小。
- **删掉 `interconnects` 属性**是为了让 USB、存储、SMMU 这几个早期必需的设备不去等
  互连驱动，也不去改原厂留下的总线投票。
- **默认 CMA 要另给一块固定的。** 上一条把 `linux,cma` 也封掉了，目标内核就没有默认
  CMA，SMMU 驱动会一直等不到依赖而不 probe。做法是在 `runtime.dtb` 里把 `linux,cma`
  改成固定的 `reg`（用的是 `0xa8000000`，32 MB）。
- **启动参数里要带交接开关**：`regulator_handoff=1`、`arm_smmu.handoff_adopt=1`、
  `clk_ignore_unused`、`quest_handoff.deadman=<秒>` 等，含义见目标内核仓库。
- **切换前在原厂侧要做的事**（脚本默认都会做）：关 Wi-Fi 和蓝牙；让屏幕熄灭并等 GPU
  空闲；关掉 UFS 的时钟门控和自动休眠；解绑 `msm-dwc3`，让 USB 控制器的流 ID 不被
  目标内核当成“正在使用”而接管。
- **deadman。** 目标内核的 `quest_handoff` 驱动带一个倒计时，到点就重启回原厂系统。
  init 在每个阶段续期；随时往 `/sys/module/quest_handoff/parameters/deadman` 写一个
  小数值就能主动回去。

---

## 5. 命令参考

```text
quest-el1 plan|load --image IMG --dtb DTB --kernel-base ADDR --dtb-addr ADDR
    (--ram S:Z ... | --iomem /proc/iomem) [--reserve S:Z ...]
    [--initrd FILE --initrd-addr ADDR] [--bootargs TEXT]
    [--report FILE] [--nomap S:Z ...] [--disable /dt/path ...]
    [--delprop /dt/path:prop ...]
quest-el1 dump-dt OUT.dtb [--root DIR] [--boot-fdt FILE]
quest-el1 report [--device PATH]
quest-el1 rehearse [--steps watchdog,rproc,cpus,mmu,copy|all] [--device PATH]
quest-el1 status | unload | exec --yes [--device PATH]
```

要点：

- `plan` 与 `load` 接受**完全相同**的参数；`plan` 只打印，不碰设备。
- 地址与大小接受十进制或 `0x` 前缀。
- `--report` 把目标设备树里只写了大小、没写地址的动态保留区钉到当前内核实际选定的
  地址，并把 hypervisor 已经拿走的安全内存加成 `no-map` 节点。这样目标内核不会把别人
  还在用的内存当成空闲。报告被截断（缺 `end`）会直接拒绝。
- `--iomem` 把顶层 `System RAM` 区间当作 `--ram`，省得手抄。
- `--disable` 用于在目标 DTB 里关掉节点，典型值是 `/soc/qseecom@c1700000`：TEE 驱动在
  目标内核里没有可靠的重新握手协议，关掉比半死不活好。
- `--delprop` 从目标 DTB 里删掉一个属性，写成 `/节点路径:属性名`。节点或属性不存在
  会直接报错，不会悄悄跳过。
- ARM64 启动协议的 1 GiB 对齐 / 32 GiB 窗口、2 MiB 镜像基址、DTB 2 MiB 映射块、
   以及 Image 头的 `text_offset`/`image_size`/flags 约束都会在规划阶段检查。

---

## 6. 模块参数

| 参数 | 默认 | 作用 |
| --- | --- | --- |
| `allow_tee` | `0` | `0`：`shared_memory_bridge`/`qseecom`/`smcinvoke` 在线即拒绝切换；`1`：只告警 |
| `stop_remoteprocs` | `""` | `pas` 表示停掉所有父驱动为 `qcom_q6v5_pas` 的 rproc；也可写逗号分隔的名字 |
| `freeze_attempts` | `5` | 冻结进程遇 `-EBUSY` 重试次数（每次间隔 200 ms），上限 20 |
| `lookup_addr` | `0` | kprobe 不可用时，手填 `kallsyms_lookup_name` 地址 |
| `trace_path` | `""` | 接收 `exec` 检查点的文件；空表示不写 |
| `skip_storage_shutdown` | `0` | 设备关机阶段跳过存储控制器和电源轨的关机回调。检查点文件因此一直可写；目标内核要直接接手仍在工作的存储时也需要它 |
| `snapshot_test` | `0` | 加载时做一次 pstore 快照，只用来测试这条通道 |
| `sdam_node` | `""` | 一个 `qcom,spmi-sdam` 节点的 DT 路径；填了才启用 SDAM 面包屑 |
| `sdam_offset` | `0` | 面包屑在 SDAM 里的偏移，必须 ≥ `0x45`（前面是寄存器，其中几个只读） |

SDAM 面包屑的用法见第 3 节，真机上用的一组完整参数见第 4 节。

`rehearse --steps rproc` 也读 `stop_remoteprocs`，演练后自动重启这些远程处理器。

---

## 7. 报告（`cat /dev/quest_el1`）字段

| 前缀 | 含义 |
| --- | --- |
| `abi` / `kernel` | 模块 ABI 版本、内核 release |
| `current_el` / `tcr_el1` / `sctlr_el1` | 异常级别与 MMU 配置 |
| `cpus online/possible` | CPU 热插拔能力 |
| `arch_check N` | 0 表示全部架构前置条件满足 |
| `allow_tee N` | 当前 TEE 策略 |
| `driver NAME present= bound=` | TEE / watchdog / rproc 驱动绑定情况 |
| `watchdog NODE compatible= available= driver=` | DT 中每个 watchdog 节点 |
| `gh-watchdog status enabled= expired= since_pet_ms=` | Gunyah 看门狗实时状态 |
| `rmem NAME BASE SIZE` | 已解析的保留区（含动态区实际地址） |
| `secure BASE SIZE` / `secure_summary` | hypervisor 拿走的内存页（只读扫描 `page->private` 标记） |
| `dmabuf_shared NAME size=` / `dmabuf_summary` | 被 mem-buf 借出、未独占的 dma-buf |
| `rehearse ...` | 最近一次可逆演练结果 |
| `end` | 报告完整；缺失即截断 |

---

## 8. 构建（本地）

模块必须针对**设备当前运行的**原厂内核输出树构建，需要该内核的 `.config`、生成头文件、
工具链和 `Module.symvers`：

```sh
scripts/build-module.sh /path/to/exact-stock-kernel-output
scripts/build-module.sh --check-only /path/to/candidate-kernel-output   # 无符号表时的链接检查
```

用户态（需要 C 编译器与 `libfdt-dev`）：

```sh
make -C user quest-el1
make -C user test
scripts/build-user-arm64.sh /path/to/dtc-source      # 静态 aarch64
make -C user CC=aarch64-linux-gnu-gcc handoff-init   # 首启 init
scripts/build-initramfs.sh user/handoff-init out/initramfs.cpio.gz
```

导出目标内核的 `Image.el1`（需要 Python 3、pyelftools、llvm-objcopy，只排除 `_end` 之后
确认不属于运行镜像的 unwind 元数据，不改写原 `Image`/`vmlinux`）：

```sh
scripts/prepare-image.py /path/to/target-vmlinux Image.el1
```

### 设备 ABI 工具

```sh
# 从 boot.img / 原始 Image 恢复 Module.symvers（KASLR 无关）
scripts/stock-symvers.py boot_a.img device/Module.symvers

# 校验一个 .ko 的每个 __versions 条目与 vermagic
scripts/check-module-abi.py --symvers device/Module.symvers \
    --vermagic '5.10.240-g9cb2f620a9a8 SMP preempt mod_unload modversions aarch64' \
    quest_el1_kexec.ko
```

`device/` 目录保存了本机实测数据：`stock-5.10.240-g9cb2f620a9a8.config`（`/proc/config.gz`
原样）、`stock-5.10.240-g9cb2f620a9a8.symvers`（14 049 个导出）、
`stock-loaded-modules.txt`（设备实际加载的 267 个 vendor 模块）。

### CI

| workflow | 内容 |
| --- | --- |
| `Host checks` | planner 测试、全部 host 单测、静态 `quest-el1`、首启 initramfs |
| `Stock-tree module build` | 对公开原厂源码做零告警编译检查 |
| `Device-ABI module build` | 用设备 config/symvers + clang r450784e 构建可加载模块，并逐项比对 CRC |
| fork `Handoff target build` | 目标内核 Image / Image.el1 / 模块 / 配置差异报告 |

---

## 9. 排障

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `insmod` 报 `invalid module format` | vermagic 或 CRC 不符 | 用 `Device-ABI` 产物；对照 `check-module-abi.py` |
| `lookup_addr` 相关报错 | kprobe 不可用 | 从设备 kallsyms 取 `kallsyms_lookup_name` 地址填参数 |
| `plan` 报 `EBUSY`/`EINVAL` | 目标地址与保留区或安全内存重叠 | 改 `--kernel-base`/`--initrd-addr`/`--dtb-addr` |
| `plan` 报「dynamically placed (size only)」 | 没给 `--report` | 先跑第一级拿报告 |
| `load` 报 `EBUSY` | 模块侧二次校验发现冲突 | 看 `plan` 打印的区间 |
| `exec` 返回 `Device or resource busy` | 冻结进程没完成，常见于刚关无线就切换 | 关无线放在准备之前，等几秒再 `exec` |
| TEE 驱动在线导致拒绝 | 默认拒绝 | 加 `allow_tee=1`，并在目标设备树里 `--disable /soc/qseecom@c1700000` |
| 切换后设备很快回到原厂系统，SDAM 里是 `0x21` | 跳出去了，目标内核在早期死掉 | 用目标内核自己的手段查：USB 串口、init 写的 SDAM 阶段码 |
| 切换后回到原厂系统，SDAM 里还是 `0x10` | 没跳出去，停在原厂一侧的收尾 | 看 `trace_path` 文件停在哪个检查点；先跑 `rehearse --steps watchdog,cpus` |
| 目标内核起来后随机崩溃、每次死在不同地方 | 原厂留下的硬件还在往被复用的内存里写 | 查无线是否关了、远程处理器是否停了、保留池是否都封了 |

## 10. 限制与已知风险

- 模块一旦进入不可返回的阶段就没有回退。切换失败时设备会自己重启回原厂系统
  （看门狗或目标内核的 deadman），最坏情况是长按电源键。没有任何分区被改写。
- 但目标内核**起来以后**跑的是真正的安卓，它能写分区。`lab/r73` 的观察者把 misc 分区
  设成只读、并让一切重启都直接回原厂而不写重启原因，就是为了防止安卓在密钥安装失败时
  自己写“清除数据”的指令。带安卓启动的 initrd 必须保留这两项。
- 安全世界不重启。TEE 句柄的所有权转移和 SCM 等待队列的排空没有实现
  （见 [TEE_HANDOFF.md](TEE_HANDOFF.md)），现在靠 `allow_tee=1` 放行加上切换前停服务。
- 目标内核是 `5.10.240-va48-H2O`，不是原厂内核。它的模块必须和它一起构建，原厂的
  vendor 模块不通用。
- 模块按设备当前固件的 ABI 编译。系统更新后要重新提取符号表、重新编译，并从第一级
  重新验证。
- 电量：设备接在电脑 USB 口上时，目标内核下的耗电大于充电。实验脚本在电量低于阈值时
  拒绝切换。

## 11. 相关文档

- [docs/BRINGUP.md](docs/BRINGUP.md)：四级上机的逐步说明与排障顺序
- [docs/TARGET.md](docs/TARGET.md)：目标内核的配置派生、构建与产物
- [DEVICE_LADDER.md](DEVICE_LADDER.md)：验证阶梯，每一级要确认什么
- [VALIDATION.md](VALIDATION.md)：真机和主机端各验证了什么、没验证什么
- [TEE_HANDOFF.md](TEE_HANDOFF.md)：安全世界交接的现状与没实现的部分
- [PROVENANCE.md](PROVENANCE.md)：来源与移植边界
- [lab/r73/README.md](lab/r73/README.md)：R73 实验目录，切换之后把目标内核和安卓带起来
  用到的脚本、观察者 init、辅助模块，以及目前的进展和已知问题

## 12. 贡献者

- [H2Omeow](https://github.com/H2Omeow) — 项目维护
- [XiaoMeow-1145](https://github.com/XiaoMeow-1145) — 贡献者
- [StonkGuy](https://github.com/StonkGuy) — 贡献者

完整名单见 [CONTRIBUTORS.md](CONTRIBUTORS.md)。

## 13. 许可

GPLv2，见 `COPYING.txt`。
