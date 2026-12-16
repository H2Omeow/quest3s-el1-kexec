# 目标内核

目标内核在另一个仓库：
[H2Omeow/oculus-linux-kernel](https://github.com/H2Omeow/oculus-linux-kernel)。
它和本仓库的加载器分开构建，两边的 `.ko` 不能混用：

- 加载器模块按**设备当前运行的原厂内核**的 ABI 编译，加载进原厂内核。
- 目标内核是 `5.10.240-va48-H2O`，带自己的一整套模块。

## 分支

| 分支 | 内容 | 用在哪 |
| --- | --- | --- |
| `handoff/240-H2O` | 基于公开的 5.10.240 原厂源码，加上 48 位用户地址空间、NTSync、内核态 root、容器所需的配置、`quest_handoff` 驱动、RPMh 的暖交接清理 | CI 构建的基线，最小 initramfs 路线用它就够 |
| `handoff/r73` | 在上面那个分支之上，给时钟、电源、互连、SMMU、存储、USB、显示、GPU、安全世界相关的驱动加了“接手”模式 | 启动安卓。说明见该分支的 `tools/quest3s/R73_HANDOFF.md` |
| `va48-quest3s` | 48 位地址空间的工作分支 | 目标构建不用它 |

为什么需要 `handoff/r73`：热切换不经过引导程序。目标内核启动时硬件停在原厂内核留下的
状态上，很多还在工作。按冷启动的假设去初始化，轻则驱动 probe 失败，重则整机硬挂。

---

## 1. 为什么不直接用仓库里的 defconfig

`vendor/quest3s_va48_defconfig` 与设备真实的 `/proc/config.gz` 对比后，**少了 11 个设备实际
加载的模块**：

```
SND_SOC_MAX98388  SENSORLOCK  VIRTUAL_SENSOR  OCULUS_CHARGING_DOCK  AK09973
USB_PDFU  LEDS_CLASS_FLASH  LEDS_QTI_FLASH  LEDS_TRIGGER_DEFAULT_ON
IIO_KFIFO_BUF  IIO_TRIGGERED_BUFFER
```

它们也不在公开的原厂 vendor defconfig 里 —— 来源是 Meta 未公开的 fragment。少一个
`CONFIG_SND_SOC_MAX98388=m`，音频就在没有任何提示的情况下消失。因此目标配置**从设备真实配置
反向派生**，而不是从公开 defconfig 正向累加。

## 2. 配置生成方式

```
设备 /proc/config.gz
        │  (tools/quest3s/device-5.10.240-g9cb2f620a9a8.config)
        ▼
merge_config.sh -m  ←  tools/quest3s/handoff-target.fragment
        ▼
    olddefconfig
```

`handoff-target.fragment` 只写**必须改的东西**：

| 类别 | 配置 |
| --- | --- |
| VA48 | `ARM64_VA_BITS=48`、`ARM64_KERNEL_VA_BITS=39`、`PGTABLE_LEVELS=4`、`ARM64_VA_BITS_48` |
| GPU VA48 | `QCOM_KGSL=m`、`QCOM_KGSL_GPU_VA48=y` |
| 同步原语 | `NTSYNC=y` |
| 已 root | `KSU=y`、`KSU_TRACEPOINT_HOOK=y`、`KSU_MULTI_MANAGER_SUPPORT=y` |
| 容器 | `SYSVIPC`、`POSIX_MQUEUE`、`FHANDLE`、`CHECKPOINT_RESTORE`、全部 namespace、`CGROUP_DEVICE/PIDS`、`DEVTMPFS`、`OVERLAY_FS`、`TUN`、`VETH`、`BRIDGE`、xt `ADDRTYPE/RECENT/LOG`、`NF_LOG_IPV4/6` |
| 首启 | `QUEST_HANDOFF=y`（见下） |
| 版本串 | LOCALVERSION="-va48-H2O"；BakaSU 35259 |
| 体积 | `LTO_CLANG_THIN`（关 FULL）、关 `DEBUG_INFO`/`BTF`/`PGO` |

## 3. `quest_handoff` 驱动

`drivers/misc/quest_handoff.c`，配置项 `CONFIG_QUEST_HANDOFF`，内建。它在
`early_initcall` 阶段做两件事。

**打印一行自检**：当前异常级别、`sctlr_el1`（MMU 是否已开）、`tcr_el1` 的
`t0sz`/`t1sz`、`VA_BITS`、页大小、页表级数、`MIDR`。拿到目标内核的日志时，这一行能
立刻确认跑的是不是预期的那个内核。

**deadman 倒计时**：由启动参数 `quest_handoff.deadman=<秒>` 设定，到点打印一行然后
`emergency_restart()`。它从很早的阶段就开始计时，覆盖整个驱动初始化过程。运行期间
可以改：

```sh
echo 600 > /sys/module/quest_handoff/parameters/deadman   # 续期
echo 0   > /sys/module/quest_handoff/parameters/deadman   # 取消
echo 3   > /sys/module/quest_handoff/parameters/deadman   # 3 秒后回原厂系统
```

它的意义是兜底：目标内核不管卡在哪，设备最后都会自己重启回原厂系统，不用去按电源键。

早期的文档说卡死的启动“能在 ramoops 里留下日志”。这在这台设备上不成立，ramoops 的内容
过不了重启。要知道死在哪，用 SDAM 和 USB 串口，见 README 第 3 节。

## 4. 构建

### CI（推荐）

fork 仓库的 `.github/workflows/target-build.yml`：

1. 取 Android clang **r450784e**（与设备内核同代，不是上游 LLVM 23）；
2. 合并「设备配置 + fragment」，`olddefconfig`，**断言那 11 个模块仍然是 `=m`**；
3. `make Image modules`；
4. 下载本仓库的 `scripts/prepare-image.py` 导出 `Image.el1`；
5. 把编出来的 `.ko` 名与设备实际加载的 267 个模块比对，列出哪些无法从公开源码构建；
6. 上传 `Image`、`Image.el1`、`Module.symvers`、`System.map`、`config`、`kernel.release`、
   `modules/`、`SHA256SUMS`。

### 本地

```sh
cp tools/quest3s/device-5.10.240-g9cb2f620a9a8.config out/.config
scripts/kconfig/merge_config.sh -m -O out out/.config tools/quest3s/handoff-target.fragment
make ARCH=arm64 LLVM=1 LLVM_IAS=1 REAL_CC=clang CROSS_COMPILE=aarch64-linux-gnu- \
     LOCALVERSION= O=out olddefconfig
make ARCH=arm64 LLVM=1 LLVM_IAS=1 REAL_CC=clang CROSS_COMPILE=aarch64-linux-gnu- \
     LOCALVERSION= O=out -j"$(nproc)" Image modules
```

`REAL_CC=clang` 不能省：原厂 `Makefile` 里有 `CC := $(REAL_CC)`，缺了它会以
`/bin/sh: 0: Illegal option --` / `No compiler specified` 失败。

导出加载器用的镜像：

```sh
python3 scripts/prepare-image.py out/vmlinux Image.el1
```

`prepare-image.py` 只在严格核对 ELF alloc 段后，排除 `_end` 之后确认不属于运行镜像的顶层
unwind 元数据（`.eh_frame`），不改写 `Image` 或 `vmlinux`。

## 5. 产物（`handoff/240-H2O` 的参考构建）

| 文件 | 大小 | 说明 |
| --- | --- | --- |
| Image | 36,438,068 B | 原始 ARM64 Image，SHA256 4e6f4a98172c7bf702d507d5f3fdecc0e0cdfa68512f9920ff74b485cacfddcd |
| Image.el1 | 34,804,224 B | run 41292654740 产物，SHA256 ff317fb1a97fb5b163f014e24fb32d0f423a795a5d7eba1cf543a34d0a4aec28 |
| `vmlinux` | ~48 MB | 符号来源 |
| `Module.symvers` | ~1 MB | 目标内核导出符号 |
| 模块 | 265 个 | 目标内核自带；与设备实际加载的 267 个 vendor 模块不是同一集合 |

## 6. 模块

设备上的原厂系统加载了 267 个 vendor 模块，其中一部分从公开源码编不出来。

`handoff/240-H2O` 在 `kernel/module.c` 里绕过了 CRC、vermagic、签名和 CFI 检查，并打开
`CONFIG_CFI_PERMISSIVE`。这只是让模块不会在加载时被拒绝，**修不了 ABI**：目标内核是
四级页表，`struct module` 等结构和原厂的不一样，原厂的 `.ko` 加载进去是未定义行为。
所以规则很简单：目标内核只加载和它同一次构建出来的模块。

两条路线对模块的用法不同：

- **最小 initramfs**：完全静态，不加载任何模块。只用来证明内核能跑到用户态。
- **启动安卓**：initrd 里原厂的模块全部换成和目标内核一起编的那套，由观察者 init 按
  顺序预载。有几个模块在交接后的状态下会卡死或硬挂，实验里是直接从加载清单和依赖表
  里去掉（`sched-walt`、`sensorlock`、`qcedev-mod`、`msm_video`）。注意安卓的 init 会按
  `modules.dep` 把没加载的模块补上，所以只改 `modules.load` 不够，依赖表里也要删。

目标内核把 `QCOM_RPMH` 和 `QCOM_COMMAND_DB` 内建，时钟、电源、互连的提供者仍然是模块。

## 7. 检查清单（上机前）

- [ ] kernel.release 是 5.10.240-va48-H2O
- [ ] Image.el1 头里 image_size ≥ 文件大小、text_offset = 0、flags 为 LE + 4K（5.10 arm64 的 Image 头 load offset 是 0，不是 0x80000）
- [ ] `grep -c '^CONFIG_NTSYNC=y' out/.config` = 1
- [ ] `grep -c '^CONFIG_KSU=y' out/.config` = 1
- [ ] `grep -c '^CONFIG_PGTABLE_LEVELS=4' out/.config` = 1
- [ ] 那 11 个模块配置仍然是 `=m`
- [ ] `CONFIG_QUEST_HANDOFF=y`
