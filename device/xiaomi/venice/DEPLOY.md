<!-- SPDX-License-Identifier: MIT -->
# 在小米 18 上准备和部署 HakiOS

[返回首页](../../../README.md) · [开发环境](START_CN.md) · [Agent 任务说明](../../../AGENTS.md) · [真机结果](STATUS.zh.md)

[原生驱动及安装材料构建步骤](bootstrap/README.md)覆盖从 IPSW 到本地 System、Firmware 和 Data 镜像的过程。下方第 4、5 节仅用于历史完整集成工程。

先看你手里有哪些材料。**如果目的是给一台原装小米 18 首次安装 iOS，请先看第三行。** 下载 13 GB 的 IPSW 之前就能判断能否完成安装。

| 当前条件 | 能完成什么 | 操作 |
| --- | --- | --- |
| 只有 GitHub 源码 | 编译设备描述、运行五组组件测试 | 在仓库根目录运行 `make check-venice`。不需要 IPSW。 |
| 需要分析或准备 Apple 系统文件 | 下载完整恢复包，验证版本和文件，解包到电脑 | 依次完成 [1](#download)、[2](#verify)、[3](#unpack)。 |
| 只有出厂状态的手机 | 首次安装需要专用的启动器、存储布局、系统卷安装器和回退工具。当前公开分支未提供这套安装包 | 保持手机原样。可在电脑上完成前三步，不要用通用机型的刷写教程。 |
| 已有完整 Venice 工程及预置系统卷的开发机 | 检查依赖、构建候选镜像、从 RAM 启动并返回澎湃 OS | 参照 [4](#integration) 核对工程，通过后再做 [5](#device)。 |

下文命令以 Bash 和仓库根目录为起点。使用独立工作目录保存镜像和解包结果，避免将 Apple 文件加入 Git。

<a id="download"></a>
## 1. 从 Apple 下载完整恢复包

[Apple CDN 直链](https://updates.cdn-apple.com/2026FallFCS/d553beb6-b169-4e47-b075-3dddaefe381c/iPhone17,1_27.3_24C69_Restore.ipsw) · [版本及校验值](https://ipsw.me/download/iPhone17,1/24C69)

这是 **iPhone 16 Pro** 的 iOS 用户空间。请用 `iPhone17,1`、`D93AP`、`27.3`、`24C69` 这组参数。不要用 OTA、其他机型的恢复包或自动选择最新版。Apple 服务器的可用性可能变化。

```bash
export WORK="$HOME/HakiOS-inputs/24C69"
export IPSW="$WORK/iPhone17,1_27.3_24C69_Restore.ipsw"
mkdir -p "$WORK"
curl --fail --location --retry 3 --continue-at - --proto '=https' \
  --output "$IPSW" \
  'https://updates.cdn-apple.com/2026FallFCS/d553beb6-b169-4e47-b075-3dddaefe381c/iPhone17,1_27.3_24C69_Restore.ipsw'
```

断线后可重跑同一条 curl 命令。如果已经用浏览器下载，只需把 `IPSW` 设为现有文件的绝对路径，同时设置并创建上面的 `WORK` 目录。换终端后需要重新设置变量。

<a id="verify"></a>
## 2. 校验 IPSW

```bash
python3 -B device/xiaomi/venice/check_ios.py ipsw "${IPSW:?请先设置 IPSW}"
```

[校验工具](check_ios.py)仅在电脑上读取文件。它先流式计算整个包的 SHA-256，再读取 `BuildManifest.plist`，验证第一条构建身份和系统卷、两个 Cryptex、设备树条目。成功时输出 `IPSW_OK iPhone17,1 D93AP 27.3 24C69`。

| 校验项 | 应得值 |
| --- | --- |
| 文件长度 | 13,224,953,031 字节 |
| SHA-256 | `3893a2f902a92be57dfdadbff707031c773d4080c596e787ec58df31e9cf0e74` |

长度不够时先续传。摘要不一致时保留失败文件供本地排查，另选空目录重新下载。不要靠改文件名、跳过校验或替换预期摘要来继续。

<a id="unpack"></a>
## 3. 在电脑上解包

推荐在 Linux 的本地文件系统上运行[通用解包脚本](../../../darwin/tools/unpack.sh)。需要 Bash 4.4+、Python 3、C 编译器、unzip、GNU sed、GNU findutils、23 及以上版本的 7-Zip（命令名 `7z`）和 [blacktop/ipsw](https://github.com/blacktop/ipsw)。解包期间需要网络。macOS 自带的 Bash 3.2 和 BSD sed 无法直接运行这份脚本，使用 Linux 环境时请将 IPSW 路径调整为该环境中的路径。

先确认磁盘能同时容纳恢复包、解包后的系统目录与临时文件。以下命令每次创建一个新目录。**不要把现有系统、工程或备份目录作为解包目标**，脚本会重新创建部分子目录。

```bash
(
  set -eu
  : "${WORK:?请先设置 WORK}" "${IPSW:?请先设置 IPSW}"
  for cmd in python3 cc unzip 7z ipsw sed find xargs; do command -v "$cmd" >/dev/null; done
  python3 -B device/xiaomi/venice/check_ios.py ipsw "$IPSW"
  IOS="$(mktemp -d "$WORK/unpacked.XXXXXXXX")"
  printf 'IOS=%s\n' "$IOS"
  VENICE_EXCLAVE=1 LC_ALL=C bash darwin/tools/unpack.sh "$IPSW" "$IOS"
  python3 -B device/xiaomi/venice/check_ios.py unpacked "$IOS"
)
```

记下打印的 `IOS` 目录。输出 `LAYOUT_OK` 表示以下关键文件和目录已就位。它不验证每个系统文件，也不生成手机启动镜像。

| 解包结果 | 用途 |
| --- | --- |
| `BuildManifest.plist`、`DeviceTree.bin` | 标识 Apple 构建版本和设备树 |
| `rootfs/` | iOS 根文件系统，包含 launchd 和 dyld |
| `cryptex/os/`、`cryptex/app/` | 系统运行库和应用资源 |
| `dyld` | 指向本次 OS Cryptex 内的共享缓存目录 |
| `var.skel` | 初始化用户数据目录所需的目录和权限信息 |

继续阅读[原生构建步骤](bootstrap/README.md)，用 `--ios` 复用含 ExclaveOS 的解包目录。没有板级固件时可先单独构建 System。

<a id="integration"></a>
## 4. 完整工程如何接上这些文件

以下步骤仅适用于已有 **Venice 完整集成工程** 的开发者。要检查工程是否具备 v520 的关键文件，在本仓库运行下面的命令，将最后一个参数换成完整工程的根目录。传入 `.` 可以检查当前目录。

```bash
python3 -B device/xiaomi/venice/check_ios.py integration .
```

公开版本会输出 `CHECK_FAILED integration` 和缺失的相对路径。请按以下顺序核对来源，不要创建空文件或用其他机型的产物填补。即使输出 `INTEGRATION_FILES_PRESENT`，也仍需跑完整清单校验。

<!-- paths of the old layout -->

| 顺序 | 完整工程中的输入与产物 | 检查方法 |
| --- | --- | --- |
| 1. 准备系统文件 | `platform/ios-24c69-d93ap-prep/` 下的专用准备工具读取同一个完整 IPSW，提取 D93AP 设备树、系统卷、两个 Cryptex 和 ExclaveOS | 先检查工具的工作目录与本机一致。旧版脚本含开发机路径，不能直接照搬。 |
| 2. 构建系统卷 | D93AP 系统构建器生成 `identity-24C69-d93ap.bin`、`system-24c69-d93ap.apfs` 及对应的卷头 | 检查版本配对、卷头和校验值。v520 集成使用的系统 APFS 长度为 4,966,633,472 字节。 |
| 3. 链接内核和驱动 | `tools/build_manifest_v1/manifests/v520.json` 引用基线内核、Venice 驱动对象、设备标识与启动内存盘 | 检查全部对象和摘要。内核、启动器、板级固件、系统卷缺少任一项都不能启动。 |
| 4. 组装 RAM 候选 | `tools/venice_desktop.py` 按已登记的试验配置构建 EFI、载体与 `candidate.img` | 只使用匹配当前设备和配置、通过离线验证的 RAM 候选。它和手机上的系统卷是两份不同的产物。 |

<!-- end -->

**复核历史构建。** 在完整工程根目录，使用其已配置的 Python 3.11+ 环境。下面两条检查适用于保留了 v520 全部构建产物的工程。它们不会启动手机。输出可能含私人路径，只在本地查看。

```bash
python3 -B tools/build_manifest_v1/manifest_build.py \
  tools/build_manifest_v1/manifests/v520.json --dry-run
python3 -B tools/venice_desktop.py desktop-v520-48m-wifi255-dhcp-pacv6-live --verify
```

R1454 的清单解析结果为 1,200 个链接输入，含 51 个模块与 24 个追加对象。RAM 候选为 185,995,264 字节，载荷为 25,868,864 字节。检查目标机型 `M261DB`、板号 `D93AP`、`panic_return_enabled=true`、`firmware_writes_enabled=false`。核对失败先定位缺少的版本和输入，不能沿用这份记录去认证另一个镜像。

<a id="device"></a>
## 5. 已部署开发机上的 RAM 启动

首次部署还需要与本机匹配的系统卷安装和恢复流程。公开仓库没有为出厂手机提供这一流程。以下步骤从 **已经配置好系统卷、数据卷和回退路径** 的小米 18 开始。

1. 检查真机为 `venice / M261DB`，澎湃 OS 在 B 槽正常启动，原厂备份及恢复路径可用。核对系统卷版本、数据卷边界和当前启动计数。仅连接这一台设备。
2. 由维护者在完整工程中选定一个**已登记、尚未运行**的 RAM 试验，确认全部输入已构建。R1454 已消费，只能用于离线复核。不要删除旧回执或改名重跑。
3. 将该试验的完整名称赋给 `VENICE_TRIAL`。在完整工程根目录构建并核验新的候选。已有同一候选时只执行 `--verify`。

```bash
python3 -B tools/venice_desktop.py "${VENICE_TRIAL:?需要未运行的试验名}" --build &&
python3 -B tools/venice_desktop.py "$VENICE_TRIAL" --verify
```

4. 核对候选摘要、退出条件、温控、USB 日志和存储写入范围。**RAM 启动也可能写入用户数据卷和运行日志。** 仅在设备所有者明确同意本轮测试、备份已验证且前面检查通过后，执行下列独立命令。运行期间保持 USB 连接。

```bash
python3 -B tools/venice_desktop.py "${VENICE_TRIAL:?需要未运行的试验名}" --ram-boot
```

5. 检查实体屏能否进入并操作桌面，分别核验 Wi-Fi 关联、DHCP 和实际网络流量。按该试验登记的退出方式返回澎湃 OS。核对 B 槽未变、启动计数加一、APFS 同步无错、USB 和 UFS 正常退出，再检查显示、系统服务和温度。出现异常先保留本地记录，停止后续启动。

**不要将 RAM 候选写入手机启动分区。** R1454 的候选大于测试机 96 MiB 的启动分区。A 槽的独立版本有不同的封装，读回结果见[真机验证表](STATUS.zh.md)。这里不提供持久刷写、修改 GPT 或切换槽位的操作。
