# HakiOS for Xiaomi 18

**在小米 18 标准版上原生运行 iOS 27.3。**

小米 18 移植开发者与维护者 · [@lcwanderer](https://github.com/lcwanderer)　｜　[部署指南](device/xiaomi/venice/DEPLOY.md) · [Agent 指南](AGENTS.md) · [真机记录](device/xiaomi/venice/STATUS.zh.md) · [English](device/xiaomi/venice/README.md)

HakiOS 将 Apple 的 XNU 内核移植到高通平台。这个分支面向小米 18 标准版（`venice`，`M261DB`），适配 SM8950、Adreno 845 和 WCN8841。在这台手机上，我们已从内存启动到 SpringBoard 桌面，通过 Wi-Fi 获取 IP 地址，并把用户数据卷挂载到 `/private/var`。

## 开始使用

| 我想做什么 | 从这里开始 |
| --- | --- |
| 在电脑上编译和测试 | [克隆与构建](#在电脑上运行)，无需手机或 iOS 镜像 |
| 准备 iOS 系统文件 | [下载并校验 IPSW](device/xiaomi/venice/DEPLOY.md#download)，再[解包到本机](device/xiaomi/venice/DEPLOY.md#unpack) |
| 在已配置的测试机上启动 | [检查完整工程与 RAM 启动条件](device/xiaomi/venice/DEPLOY.md#device) |
| 让 Codex、Antigravity 等 Agent 接手 | [复制任务提示词](AGENTS.md#prompt) |

## 原生源码与首次安装

[原生驱动](device/xiaomi/venice/native/) · [UEFI 与 BootShim](device/xiaomi/venice/uefi/) · [PID 1](device/xiaomi/venice/init/) · [构建命令与本地材料](device/xiaomi/venice/bootstrap/README.md)

本次公开了 52 个内核源码入口和电脑端安装材料生成工具。可以从本地 IPSW 开始准备系统卷。有匹配的原厂固件时，可继续生成全新的 APFS 分区镜像和编译输入。

**开发状态**　新增原生源码尚未构建或试装。[一条命令构建入口](device/xiaomi/venice/bootstrap/build_local.py)面向单核 RAM 调试。完整的多核桌面、运行时集成和新机分区安装流程尚未打通。请勿将 IPSW、分区镜像或 RAM 测试镜像刷入手机。

## iOS 镜像

构建系统卷需要自行从 Apple 下载 **iPhone 16 Pro 的 iOS 27.3 完整恢复包**，仓库不分发 Apple 系统文件。表中的文件名直连 Apple 下载服务器。请选择完整恢复包，OTA 增量包不能用于这套流程。

| 项目 | 真机使用的版本 |
| --- | --- |
| iPhone 型号与板号 | `iPhone17,1` · `D93AP` |
| 系统与构建号 | iOS 27.3 · `24C69` · arm64e |
| 文件 | [iPhone17,1_27.3_24C69_Restore.ipsw](https://updates.cdn-apple.com/2026FallFCS/d553beb6-b169-4e47-b075-3dddaefe381c/iPhone17,1_27.3_24C69_Restore.ipsw) · 13.22 GB |

[部署指南](device/xiaomi/venice/DEPLOY.md)提供下载命令、SHA-256、解包后的目录结构和每一步的核验办法。**IPSW 提供 iOS 系统文件，小米 18 的引导和驱动由 Venice 工程提供。**

## 在电脑上运行

使用 macOS 或 Linux，准备 Git、Python 3.10+、Make 和带 ASan、UBSan 的 Clang。

```sh
git clone --branch venice https://github.com/lcwanderer/hakios-xnu-kernel.git
cd hakios-xnu-kernel
CC=clang CXX=clang++ make check-venice
```

这条命令检查板级配置，生成头文件，再编译并运行 [Wi-Fi](device/xiaomi/venice/port/wlan/)、[图形](device/xiaomi/venice/port/graphics/)、[外设与调频](device/xiaomi/venice/port/peripherals/)、[存储](device/xiaomi/venice/port/storage/)和[菜单](device/xiaomi/venice/port/boot/)五组测试。成功时末行显示 `Venice host checks passed. No device was used.`。

## 真机进度

以下结果来自小米 18 上的 [R1454 / v520 集成版本](device/xiaomi/venice/STATUS.zh.md)。[公开源码索引](device/xiaomi/venice/port/README.md)列出了可在电脑上单独运行的部分。

| 功能 | 实测结果 | 仍在处理 |
| --- | --- | --- |
| 桌面与启动 | 内存启动进入 SpringBoard，可返回澎湃 OS | 脱离电脑冷启动、双系统切换与回退 |
| Adreno 845 | 硬件渲染和面板送显已工作 | 液态玻璃局部异常、复杂场景掉帧，尚未稳定达到 120 fps |
| Wi-Fi | 扫描、关联、DHCP 已通过，测试记录显示 DNS 和 HTTPS 可用 | 设置偶发误报加入失败、重连与持续吞吐 |
| APFS | 数据卷读写与同步通过，正常重启前后事务号衔接 | 异常重启恢复、应用数据完整性 |
| USB | CDC 调试与 NCM 数据传输可用 | 拔插重连与冷启动枚举 |
| 音频与触感 | 扬声器已有声音 | 杂音、麦克风、铃声振动和触感 |
| 其他外设 | 蓝牙、相机、蜂窝与指纹仍在适配 | 配对与音频、预览与录像、通话与数据、录入与解锁 |

## 参与开发

欢迎向 `venice` 分支提交 Pull Request。请注明机型、提交号、复现步骤和预期表现，仅附脱敏后的最小复现材料。提交前请阅读[贡献指南](CONTRIBUTING.md)。

本移植基于 [HakiOS XNU Kernel](https://github.com/oosexgang/hakios-xnu-kernel) 和 [Apple XNU](https://github.com/apple-oss-distributions/xnu)。感谢[上游开发团队](https://github.com/oosexgang/hakios-xnu-kernel/blob/af2c28996adea7dabcc63fe323a8170e1e8b9dd3/README.md#developers)和社区贡献者。

Venice 原创设备资料、独立工具与文档使用 [MIT](device/xiaomi/venice/LICENSE)。XNU 衍生代码沿用 [APSL 2.0](LICENSES/other/APSL-2.0)，其他文件保留各自许可，详见 [NOTICE.md](NOTICE.md#xiaomi-venice)。
