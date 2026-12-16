# 验证记录

这份文档只记“验证过什么、用什么证据、没验证什么”。操作步骤在
[docs/BRINGUP.md](docs/BRINGUP.md)，各级的通过标准在 [DEVICE_LADDER.md](DEVICE_LADDER.md)。

## 真机验证

设备：一台零售版 Quest 3S，原厂内核 `5.10.240-g9cb2f620a9a8`。
目标：`5.10.240-va48-H2O`（内核仓库 `handoff/240-H2O`，后期为 `handoff/r73`）。
时间：2026-10 底到 2026-12-16。

| 项目 | 结果 | 证据 |
| --- | --- | --- |
| 模块加载、符号绑定、`/dev/quest_el1` 报告 | 通过 | 报告内容（`current_el 1`、`arch_check 0`、以 `end` 结尾） |
| 从 `/proc/device-tree` 生成运行时设备树 | 通过 | 目标内核用它启动成功 |
| 地址规划、装载、逐段校验 | 通过 | `status` 报 `loaded=1`；多组地址布局都用过 |
| 最终跳转 | 通过 | SDAM 阶段码 `0x21`，回原厂系统后读出 |
| 目标内核启动 | 通过 | 目标内核自己建的 USB 串口上的完整内核日志 |
| 目标内核上启动安卓到系统界面 | 通过 | 同上，加上在目标内核上的实际操作（adb、应用、容器） |
| 回到原厂系统 | 通过 | 写 deadman 或任何重启之后，设备以原厂内核重新启动，系统和数据照常 |

原始日志里有设备的序列号等标识，没有放进仓库。

**成功率。** 启动安卓不是每次都成功。有一部分尝试在安卓起来之前就死掉，实验用的外层
脚本（`lab/r73/host/boot_r73.sh`）会自动重试，默认最多三次。失败的那几次设备都自己回到
了原厂系统。

**没有验证的：**

- 第二级的可逆演练在 2026-11-01 的首跳修复之后没有单独重跑并留记录。
- “最小 initramfs 加 `bringup.sh` 默认参数”这条路径的第四级没有成功记录。
- 原厂固件的其他版本、其他设备个体。
- 长时间运行的稳定性、休眠唤醒。
- 安全世界句柄的正式交接（见 [TEE_HANDOFF.md](TEE_HANDOFF.md)）。现在能工作靠的是
  切换前停服务，不是协议。

### 走过的弯路

**首跳的 BTI 落点（2026-11-01 修复，`823f76c`）。** 原厂和目标内核都开了内核态 BTI。
切换的入口桩用 `br` 跳进 `quest_el1_transition`，而后者以 `BTI c` 开头；`br` 的目标
必须是 `BTI j` 或 `BTI jc`。于是第一条指令就触发异常，目标内核完全没有机会执行，
表现是没有任何日志的复位。演练用的返回桩有同样的问题。修复是把两个入口都改成
`BTI jc`。在此之前仓库里“四级全部成功”的说法没有证据支持，已经撤回。

**pstore。** 早期的设计把重启后的 `/sys/fs/pstore` 当作唯一证据，为此还专门把 ramoops
钉在固定地址。实测这台设备上 ramoops 的内容过不了一次重启，一次普通的 `adb reboot`
之后就是空的。后来改用 PMIC 的 SDAM 存阶段码，用目标内核自己的 USB 串口传日志。

**目标内核里随机位置的崩溃。** 一度每次死在不同的进程上。查到两个互相独立的原因：
切换时 Wi-Fi 还连着，WLAN 芯片继续往已经被复用的页里写；以及空闲内存里有几页“能读写、
不能执行”，驱动代码落在上面时 CPU 会滑过整页不执行。后者推断是原厂内核把页共享给别的
虚拟机时留下的第二阶段权限，页的来源没有直接证实。`lab/r73/kmod/r73_xnscan` 在加载
驱动之前扫出这些页并扣住不放。

---

## 模块构建验证

仓库包含两类模块构建流水线：

### 1. 设备精确 ABI 构建（`Device-ABI module build`）

使用真机提取的 `device/stock-5.10.240-g9cb2f620a9a8.config`、从设备 `boot_a.img` 恢复的 `device/stock-5.10.240-g9cb2f620a9a8.symvers`（14,049 个导出符号）以及与设备同代的 Android clang `r450784e` 构建可加载的 `quest_el1_kexec.ko`。构建产物通过 `scripts/check-module-abi.py` 逐项核对 `__versions` CRC 与 `vermagic`（`5.10.240-g9cb2f620a9a8 SMP preempt mod_unload modversions aarch64`），并已在真机加载验证。

要使用完整设备构建资料编译可加载模块，可运行：

```sh
scripts/build-module.sh /path/to/exact-stock-kernel-output
```

### 2. 公开源码树候选检查（`Stock-tree module build`）

GitHub Actions 的 `Stock-tree module build` 在公开 stock 源码 `729ec6c4b2086454e0157cbc810f5a460789cc67` 上用 `vendor/oculus_anorak_defconfig` 和 Android clang `r416183b` 准备候选输出树，然后对本模块执行 `--check-only`：全部 20 个目标文件和 Full LTO 链接零编译警告（该配置为 VA39、三级页表、CFI、SCS、MODVERSIONS，`QCOM_WDT_CORE=m`、`GH_VIRT_WATCHDOG=m`）。

候选检查用于在没有设备 `Module.symvers` 的通用环境中做编译与链接回归测试，`--check-only` 会跳过 unresolved symbol 与 CRC 校验且不生成 `.ko`：

```sh
scripts/build-module.sh --check-only /path/to/candidate-stock-output
```

构建流程及上游来源见 [README.md](README.md) 与 [PROVENANCE.md](PROVENANCE.md)。

---

---

## 主机测试

模块里真正的生产函数被编进主机程序，注入桩之后运行。当前的数量：

| 测试 | 覆盖 | 数量 |
| --- | --- | --- |
| `tests/test_memory_guard.py` | `kernel/memory_guard.c`：可用内存、固件与嵌套资源冲突、资源树遍历、设备树 2 MiB 映射块、静态与动态保留区、多个 `reg` 元组、格式错误和整数边界。带 UBSan | 36 |
| `tests/test_handoff.py` → `handoff_exec` | `exec` 的控制流：互斥、冻结、probe 阻断、内存拒绝后的解除、平台预检失败回滚、远程处理器停止失败后重启、进入不可逆阶段后失败则 panic | 11 |
| → `compat_bindings` | 未导出符号的绑定和初始化、冻结重试上限 | 13 |
| → `sdam_record` | SDAM 面包屑的记录格式、偏移下限、读回和各种失败 | 8 |
| → `platform_rollback` | 平台层：两种看门狗、设备树看门狗清单、`allow_tee`、演练后的恢复、关机回调的替换与撤销 | 50 |
| `make -C user test` | 规划器：报告解析、动态保留区钉住、安全区间合并、`--disable`、`--delprop`、`/proc/iomem` 解析、设备树生成的往返等价 | — |

```sh
make -C user test
python3 tests/test_memory_guard.py
python3 tests/test_handoff.py
```

主机测试用的地址都是合成的（见 [tests/fixtures/synthetic-plan](tests/fixtures/synthetic-plan/README.md)），
只验证规划器和检查逻辑本身。真机上用的永远是设备实时的 `/proc/iomem` 和运行时设备树。

---

## 平台层的行为边界

这一节记录代码在几个关键点上到底做什么，方便对照。

**SCM 关机回调。** 原厂的回调会停掉 PMIC 仲裁器，这对“马上要跳进另一个内核”是错的。
模块把它换成只做记录的版本，保留 SCM 和 PMIC 的现状。

**看门狗。** 两种都支持。普通的那种：先停安全看门狗，必须成功；再停喂狗定时器、关
应用看门狗、读回寄存器为零。Gunyah 的那种：同样先请求停安全看门狗，但这一步失败只
告警（原厂的关闭路径也是这么处理的），然后独立要求 hypervisor 一侧的停用和状态检查
通过。任何一种没关干净，模块都会 panic 而不是跳转。

**TEE 驱动。** `shared_memory_bridge`、`qseecom`、`smcinvoke` 有绑定的设备时，预检默认
拒绝。`allow_tee=1` 把拒绝改成告警，仅此而已，它不做任何交接。

**存储。** `skip_storage_shutdown=1` 时，设备关机阶段跳过存储控制器和电源轨的回调，
存储保持上电、链路保持建立，由目标内核接手。

**动态保留区。** 报告列出原厂内核实际选定的所有保留区地址。`--report` 把目标设备树里
只写了大小的节点钉到这些地址；没有报告时规划会被拒绝，手工加 `--reserve` 也绕不过去。
