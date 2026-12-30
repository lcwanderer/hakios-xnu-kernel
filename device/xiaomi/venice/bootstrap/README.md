<!-- SPDX-License-Identifier: MIT -->
# Venice 原生源码与首次安装材料

[首页](../../../../README.md) · [IPSW 下载与解包](../DEPLOY.md) · [Agent 使用说明](../../../../AGENTS.md)

这是小米 18 标准版 M261DB 的开发源码。目标为 iPhone17,1 / D93AP / iOS 27.3 (24C69)，开发参照为 R1454。这里的脚本只在电脑上生成文件。本次按源码发布，尚未编译或试装。

| 源码入口 | 用途 |
| --- | --- |
| [原生驱动](../native/) · [映射表](../native/sources.json) | 52 个翻译单元，包括 Adreno、HFI 送显、WCN8841、蓝牙、触控、音频、调频、USB、相机、蜂窝、APFS 和 UFS |
| [目标设备树](../target/venice/) | 生成 SM8950 的硬件资源表。保留上一级的主机测试配置 |
| [stock.py](stock.py) | 读取本地原厂输入，生成设备专用头文件。固件本身不进仓库 |
| [system_image.py](system_image.py) · [volumes.py](volumes.py) | 根据解包目录建 System APFS、构造卷头和数据卷，输出新的稀疏文件 |
| [overlay.py](overlay.py) | 将独立驱动源码和本次安装的头文件放入隔离的 XNU 编译树 |
| [init](../init/) · [boot_volume.py](boot_volume.py) | 构建 arm64e PID 1 和最小 Boot 内存盘 |
| [UEFI](../uefi/) · [carrier.py](carrier.py) | Mu Host、BootShim、48 MiB 载荷布局与 RAM 镜像组装 |
| [用户空间](../userland/wifi/) | en1 的 Darwin DHCP 客户端服务源码，尚未集成进最小内存盘 |

## 先选要做的阶段

1. 仅有 IPSW 时可准备系统卷。使用 Linux、Bash 4.4+、GNU 工具、Python 3.11+、7-Zip 23+、unzip、C 编译器和 ipsw。工作目录应在仓库外，支持符号链接、区分大小写和稀疏文件。
2. 构建机型相关材料还要有机主自行取得的原厂固件、对应设备树和编译工具。请先准备下方的输入。不要使用设备备份或个人目录代替固件树。
3. 准备内核与 PID 1 使用 macOS 和 Xcode iPhoneOS 工具链。参考 [XNU 构建环境](../../../../Documentation/building.md)。编译 PID 1 使用本地授权的签名身份。
4. 如果只有本仓库，请在缺少必需输入的阶段停止。现有 EFI 源码入口针对单核启动调试。v520 多核桌面、系统服务及图形运行时尚未完整接入，也没有供原装手机使用的无损分区安装和回滚程序。单靠 IPSW 不能启动这套系统。

## Agent 一次调用

已准备完整输入和工具链时可从仓库根目录调用 [build_local.py](build_local.py)。macOS 需使用新版 Bash 和 GNU 用户工具。若在 Linux 解包，请在 Mac 上使用 `--ios` 传入包含 ExclaveOS 的完整目录，保留符号链接。请使用下方第 2 节的本机固件目录。同一工作目录不要重复运行。

```bash
python3 -B device/xiaomi/venice/bootstrap/build_local.py \
  --ipsw "$HOME/HakiOS-inputs/24C69/iPhone17,1_27.3_24C69_Restore.ipsw" \
  --work "$HOME/HakiOS-build/venice-new" \
  --stock "$HOME/HakiOS-inputs/stock-venice" \
  --stock-boot "$HOME/HakiOS-inputs/boot.img" \
  --mu "${MU_DIR:?Mu BaseCore 源码目录}" --sign "${SIGNING_IDENTITY:?本地签名身份名称}"
```

程序依次请求生成系统卷、安装材料、原生内核、最小内存盘、XNUP、[单核 EFI](efi.py) 和 RAM 文件。任一阶段失败都会停止，保留工作目录供定位。默认关闭持久化写入、GPU、Wi-Fi 和音频。这条路径用于内核与引导开发，尚未证明可以启动桌面。

## 1. 准备系统卷

在仓库根目录执行。先按[下载指南](../DEPLOY.md#download)把完整恢复包放到电脑上。以下各段共用 `B`、`IPSW` 和 `WORK`。每次准备使用全新的输出目录。

```bash
B=device/xiaomi/venice/bootstrap
IPSW="$HOME/HakiOS-inputs/24C69/iPhone17,1_27.3_24C69_Restore.ipsw"
WORK="$HOME/HakiOS-build/venice-system"
python3 -B "$B/first_install.py" prepare --ipsw "$IPSW" --work "$WORK"
```

该命令调用仓库内的解包脚本，并打开 ExclaveOS 提取，读取本地设备树，再生成 `system-24c69-d93ap.apfs` 和设备标识。可复用 `$WORK/ios`。使用已有目录时，必须包含 `exclave/System/ExclaveKit`、`rootfs`、`cryptex/os`、`cryptex/app`、`dyld`、`var.skel` 和设备树。

## 2. 生成安装材料

本地 `STOCK` 按以下结构存放。固件只从自己拥有的同版本机型资料中取得。保持匹配版本；不混用不同地区的射频配置。

```text
STOCK/
  android.fdt                       本机匹配面板的完整 FDT
  modem/fig/amss20.bin
  modem/fig/qdss_trace_config_v2.cfg
  modem/fig/regdb.bin
  bluetooth/cgobtnv20.b27
  fw/fig/regdb_xiaomi.bin
  fw/fig/bd_venice.elf
  fw/fig/aux_ucode20.elf
  fw/fig/phy_ucode20.elf
  fw/...                            驱动使用的其余本机固件
```

`fw/` 会整目录打进 64 MiB 只读固件卷。此处应只放为驱动准备的文件，不能放整包 OTA、无线配置、设备校准备份、账号或日志。当前工具不自动从 OTA 提取或筛选整套固件。

```bash
IOS="$WORK/ios"
WORK="$HOME/HakiOS-build/venice-native"
STOCK="$HOME/HakiOS-inputs/stock-venice"
python3 -B "$B/first_install.py" prepare --ios "$IOS" --stock "$STOCK" --work "$WORK"
```

也可以直接使用 `--ipsw "$IPSW"` 代替 `--ios "$IOS"`，一次完成第 1、2 步。程序按原工程的 200 GiB unixnu 几何输出 `unixnu.img`（逻辑大小 200 GiB）。复制稀疏文件时注意目标磁盘可能展开全部空洞。

| 相对起点 | 文件布局 |
| --- | --- |
| 0 | SHNGROOT v2 卷头 |
| 1 MiB | System APFS |
| 15 GiB | 预留 HKLOG，64 MiB |
| 16 GiB | Firmware APFS，64 MiB |
| 32 GiB | Data APFS，结束于末尾 64 MiB 保留区之前 |

Data 卷和 `generated/identity.h` 成对生成。内核要用同一个工作目录中的标识。该文件布局只描述全新空白镜像。不能覆盖已安装的 unixnu 分区，覆盖会丢失已有 Data 和日志。

## 3. 内核和启动内存盘

将准备结果放在构建机的仓库外。若换了机器，重新设置 `WORK` 和 `IOS`。需要本机 iPhoneOS SDK、XNU 构建依赖及可用的签名身份。

```bash
python3 -B "$B/first_install.py" kernel --work "$WORK"
python3 -B "$B/boot_volume.py" --work "$WORK" --ios "$IOS" --sign "${SIGNING_IDENTITY:?本地签名身份}"
```

内核入口使用独立的 `xnu/` 和 `deps/`，通过 `HAKIOS_VENICE_WORK` 放入原生实现。默认的 `make check-venice` 仍然只覆盖原来的组件。Boot 卷生成器使用仓库内的静态 init 和解包目录中的初始数据目录结构。它不包含私有应用、开发者的系统服务包、账号或密钥。内核对象和接口仍在移植，当前未确认能从干净检出链接出桌面内核。

## 4. 有配套集成输入时组装 RAM 文件

以下命令以本地已有的匹配内核、单核试验参数和原厂 boot 文件为前提。单核 EFI 从公开源码生成，要求 `rd=md0 cpus=1`。Mu BaseCore 使用 [cfb93724](https://github.com/microsoft/mu_basecore/tree/cfb93724a06ff86ff5ba971413368a7809ee42a5)，需先备好 BaseTools、Clang、LLVM 与 LLD。BootShim 从源码构建，原厂 GKI 从机主的原厂镜像读取并按版本核对。

```bash
python3 -B "$B/first_install.py" payload --work "$WORK" \
  --kernel-file "${KERNEL_FILE:?匹配的 arm64e 内核}" --ramdisk "$WORK/flashboot.apfs" \
  --cmdline "${CMDLINE_FILE:?经维护者确认的内核参数文件}"
python3 -B "$B/efi.py" --work "$WORK" --mu "${MU_DIR:?Mu BaseCore 源码目录}"
python3 -B "$B/carrier.py" --work "$WORK" --mu "$MU_DIR" \
  --efi "$WORK/venice-md0-48m.efi" --stock-boot "${STOCK_BOOT:?原厂 boot 文件}"
```

输出为 `root.xnup` 和 `candidate-ram-only.img`。程序不操作设备。RAM 镜像超出 96 MiB 的启动分区容量，不得刷入启动分区。没有匹配的 EFI、设备安装器与恢复方案时不要尝试启动。
