# 来源与构建边界

这份文档说明仓库里每一部分是从哪来的、用什么资料构建的、哪些东西不在仓库里。

## 加载器

模块核心起点是 [fabianishere/kexec-mod](https://github.com/fabianishere/kexec-mod)
的提交 `4ba956fd60b29d2fea324515596b392afdcfa2c5`。上游副本独立保留，
本目录单独进行 Quest EL1 适配。保留代码原有版权和 GPLv2 许可，详见
[COPYING.txt](COPYING.txt)。

## 设备精确 ABI 构建资料（已真机验证）

仓库 `device/` 目录保存了从零售版 Quest 3S（内核版本 `5.10.240-g9cb2f620a9a8`）
实机提取的构建基准资料：

- `device/stock-5.10.240-g9cb2f620a9a8.config`：由真机 `/proc/config.gz` 原样导出（保留 VA39、4 KiB 页、三级页表、CFI、Full LTO、SCS 和 MODVERSIONS，且未开启 `CONFIG_KEXEC`）；
- `device/stock-5.10.240-g9cb2f620a9a8.symvers`：通过 `scripts/stock-symvers.py` 从真机 `boot_a.img` 恢复的 14,049 个导出符号 CRC；
- `device/stock-loaded-modules.txt`：设备实际加载的 267 个原厂 vendor 模块清单。

`Device-ABI module build` 工作流使用上述真机配置、符号表以及与设备同代的 Android
clang `r450784e` 构建 `quest_el1_kexec.ko`，并通过 `scripts/check-module-abi.py`
完成全量符号 CRC 与 `vermagic` 校验。该产物已在 Quest 3S `5.10.240-g9cb2f620a9a8`
真机上成功加载并完成向目标内核的热切换（证据见 [VALIDATION.md](VALIDATION.md)）。

## 公开源码候选检查边界

除真机 ABI 构建外，仓库保留了基于公开 Quest 3S Linux 5.10.240 源码快照
（提交 `729ec6c4b2086454e0157cbc810f5a460789cc67`）与 `vendor/oculus_anorak_defconfig`
的候选编译检查（`scripts/build-module.sh --check-only`）。

`--check-only` 会执行 C/汇编编译、LTO 到原生 ELF 的链接以及 modpost，并设置
`KBUILD_MODPOST_NOFINAL=1`，不生成 `.ko`。由于候选配置不包含设备 `Module.symvers`，
modpost 会跳过 unresolved symbol 与 CRC 检查；该模式仅用于无设备资料时的编译回归检查，
实际装机必须使用基于 `device/` 真机资料构建的 `.ko`。

## 目标内核

目标内核在另一个仓库构建：
[H2Omeow/oculus-linux-kernel](https://github.com/H2Omeow/oculus-linux-kernel)，基于同一个
公开源码快照 `729ec6c4b208`。版本号仍是 `5.10.240`，但它是四级页表、48 位用户地址空间，
并带有本项目加的扩展和接手改动。它的 `Module.symvers` 和模块属于目标内核，不能拿来
构建或替代加载进原厂内核的加载器模块。分支和构建记录见
[docs/TARGET.md](docs/TARGET.md) 以及该仓库的
[`tools/quest3s/BUILD_ARTIFACTS-240.md`](https://github.com/H2Omeow/oculus-linux-kernel/blob/handoff/240-H2O/tools/quest3s/BUILD_ARTIFACTS-240.md)。

## 用户态工具的依赖

`quest-el1` 用外部的 libfdt：主机上链接系统的开发包，静态 aarch64 版本由
`scripts/build-user-arm64.sh` 从调用者提供的 dtc 源码编译。验证过 dtc 1.7.2。仓库里不
复制这份依赖，它的许可和版权以其源码为准。

## `lab/r73` 实验目录

`lab/r73/` 里的脚本、观察者 init、辅助模块和内核补丁脚本都是为这个项目写的，按实验时的
样子保留，入库时把作者电脑上的绝对路径和构建身份换成了占位值。

不在仓库里、也不会放进来的东西：

- 任何原厂的二进制：启动镜像、initrd、vendor 模块、固件、SELinux 策略。要用就从自己的
  设备上取。
- 取得 root 的工具。
- 抓到的日志和设备端的准备脚本。它们含设备的序列号、启动参数里的校验值等标识。
- 构建产物（内核镜像、模块、initrd）。

各项验证记录见 [VALIDATION.md](VALIDATION.md)。
