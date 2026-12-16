# R73 内核切换器 —— 发布与使用

这份说明给想在自己的 Quest 3S 上试 R73 热切换的人。它把仓库里零散的脚本装成一个能直接
跑的图形工具，并说清楚**哪些东西我们可以给、哪些必须你自己准备、为什么**。

> 先读懂风险再用。切换过程会在一台真实设备上停系统服务、改运行时 SELinux 策略、解绑 USB
> 控制器、卸载无线驱动，然后把设备交给一个实验性内核。只在你自己的、你清楚后果的设备上用。
> 失败的交接可能需要物理方式恢复（关机重开）。详见仓库根的 `README.md` 和 `docs/BRINGUP.md`。

## 这不是“下载即用”

有三样东西**不可能**放进这个发布包，所以它是一套**复现套件**，不是一键工具：

1. **initrd 和原厂内核镜像不分发。** 切换用的 `initrd.cpio.gz.*` 是在 Meta 原厂 Android
   initramfs 基础上改出来的（含原厂 `/init`、模块、策略）；原厂标签还要用原厂内核
   `Image.boot`。这些是 Meta 专有系统的衍生物，我们不随包分发。本仓库 `lab/r73/initrd-tools/`
   给的是**工具**，你用它从**你自己设备的**原厂 initramfs 现做。
2. **root 工具不是我们的。** 切换的第一步要先在原厂系统上拿到 root，用的是一个外部的
   CVE 提权脚本（`Quest3-3s_CVE_Root_Tools` 一类），仓库从不包含它，也不转发，只能指路。
3. **设备端准备脚本内嵌你的序列号。** 见 `payload/README.md`：它带本机启动参数和校验值，
   要照着契约自己写一份、填你自己的序列号。

还有一条不是“墙”但限制很死：**整套交接只在一个特定原厂版本上验证过**
（Quest 3S，stock `5.10.240-g9cb2f620a9a8`，见仓库 `device/`）。保留内存布局、SMMU 的
SID、模块加载顺序都是对着这一版固件调的——**机型或系统版本不同，基本起不来**，而且可能
触发开机前就死机的循环。

## 两条使用路线

### 路线 A：切回原厂内核线（标签 r73z…，最成熟）

用**原厂内核** + 一个改过的 initrd。**不需要**本包的内核镜像。

1. 用 `lab/r73/initrd-tools/` 从你自己设备的原厂 initramfs 做一个 `initrd.cpio.gz.<标签>`
   （要带上观察者 `/init` 和两道保险，见 `payload/README.md` 和 BRINGUP 第 10 节）。
2. 放进 `<安装目录>/r73-work/`。

### 路线 B：自编内核线（标签 r73k4，较新、上机次数少）

用我们**自己重建的 GPL 内核**。本包的内核镜像就是给这条路线用的。

1. 把 release 附件 `r73k4.Image` 放进 `<安装目录>/r73-work/kimg/`。
2. 这条路线的 initrd 里要装**和这个内核 ABI 匹配的内核模块**（`.ko`）。模块同样是 GPL、
   可以给（源码在上面那个内核仓库的 `handoff/r73` 分支，`vermagic` 为 `5.10.240-va48-H2O+`）。
   两种办法任选其一：

   **办法一（最稳妥，自己编）**：从 [`H2Omeow/oculus-linux-kernel`](https://github.com/H2Omeow/oculus-linux-kernel)
   的 `handoff/r73` 分支、按 `lab/r73/kbuild/` 的配方编一套内核+模块，再用
   `initrd-tools/pack_k.sh <基底initrd标签> r73k4 <内核树>` 一步做出 `kimg/r73k4.Image` 和
   `initrd.cpio.gz.r73k4`（自己编的 Image 和模块天然匹配）。

   **办法二（用附件，省去编译）**：下载 release 附件 `r73k4-modules.tar.gz`（就是 r73k4 启动时
   用的那套重建模块，含 `lib/modules` 全树和随附的 `r73k4-modules.manifest.txt`），覆盖进你的基底
   initrd 的 `lib/modules`，再重打包。

   > **基底必须是你已经做好的 R73 式 initrd**（即你按路线 A 为同一原厂版本做出来的那个，已含观察者
   > `/init`、两道保险，以及 `r73_btf` / `r73_nosuspend` / `r73_xnscan` 这几个 helper 模块）。
   > `replace_initrd_entry.py` **只替换已有条目、不新增**，所以裸原厂 initrd（没有 r73_* 模块）会失败。
   > 换句话说：办法二是把一个**能用的 r73z 版**换成 r73k4，不是从零做 initrd。

   ```bash
   mkdir mods && tar xzf r73k4-modules.tar.gz -C mods      # 展开出 mods/lib/modules/*
   args=$(cd mods && for p in $(cat /path/to/r73k4-modules.manifest.txt); do printf '%s=%s ' "$p" "$PWD/$p"; done)
   python3 initrd-tools/replace_initrd_entry.py \
       initrd.cpio.gz.<你的R73基底标签> initrd.cpio.gz.r73k4 \
       $args lib/modules/r73_compat_config.ko=      # 末尾这项删掉 r73k4 不用的 compat 模块
   ```
   做好的 `initrd.cpio.gz.r73k4` 放进 `r73-work/`，`r73k4.Image` 放进 `r73-work/kimg/`。

   > 已验证：拿本项目的 r73z83 基底跑上面这条命令，产出的 `initrd.cpio.gz.r73k4` 与 r73k4 实际
   > 启动用的那个 **逐字节一致**（sha256 相同）。你的基底不同，产物会不同，但模块集会是这套重建模块。

> 提示：`r73k4` 按记录只成功启动过一次、还在等多次验证。先在路线 A 上把流程跑通，再试它。

## 装配步骤

```bash
# 1. 取得本仓库(release 源码包，或 git clone)，进到这个目录
cd lab/r73/release

# 2. 装成一个可运行目录(全在本机、可反复跑、不碰设备)
bash setup.sh ~/r73-switch

# 3. 按 setup 末尾列出的“还差三样”补齐:
#    - ~/r73-switch/root_tool          (你自己的外部提权脚本)
#    - ~/r73-switch/r73-work/kimg/r73k4.Image   (路线 B,release 附件)
#    - ~/r73-switch/r73-work/initrd.cpio.gz.<标签> (用 initrd-tools 自己做)
#    - 以及 ~/r73-switch/r73-work/payload/ 里按契约写好的设备端脚本

# 4. 启动图形切换器
cd ~/r73-switch/r73-work && python3 kswitch.py
```

图形界面里：第一步「获取 root」在原厂系统下运行你的 root 工具（输出全丢弃，只看 `adb shell id -u`）；
第二步「切换内核」选镜像标签后交接。两步分开、各自由你点。切换任务在后台运行，守到设备
回到原厂系统为止，关窗口不中止它。界面不显示序列号。

> 界面右下角的「进入 R73 之后」几个按钮（Arch 容器 / VR 桌面）属于**另一项还在进行的实验**
> （容器里跑 Linux 桌面、接进头显），它有未解决的显卡挂起问题，**不在本 release 范围内**；
> 这些按钮要配合单独的容器/VR 设置才有用。本 release 只负责内核切换本身。

## 依赖

- 电脑：Linux、`adb`（Android platform-tools）、`python3`、`python3-pyqt5`、`sha256sum`。
- 设备：Quest 3S，原厂 `5.10.240-g9cb2f620a9a8`，已解锁 / 可被上面那个 root 工具提权。
- 连接：USB 数据线。切换期间设备会短暂断开 USB 一两分钟，属正常。

## 校验

release 附件随附 `SHA256SUMS`：

```
14a402c98dd55a353bdbd8b70d7c263d413223615742e548b07c72c711c39bc2  r73k4.Image
d576fb7cef9c915f48bbac62dc99d7cda710b4bcf1cdd35249eb30eac6c584ce  r73k4-modules.tar.gz
```

（内核启动后自报版本 `5.10.240-va48-H2O+`；模块包里的 `.ko` vermagic 与之一致。）

## 已知问题

- 启动不是每次成功：部分尝试在安卓起来前死掉；失败后设备会自动回原厂系统。
- 自编内核（r73k4）验证样本少。
- 接在电脑 USB 口上是净掉电的；低于下限电量切换脚本会自己中止。
- Arch/VR 桌面的显卡挂起、真休眠、声音/麦克风/底座等见仓库 `lab/r73/README.md`——不属本 release。
