<!-- SPDX-License-Identifier: MIT -->
# 小米 18 标准版开发入口

[下载与部署](DEPLOY.md) · [Agent 使用说明](../../../AGENTS.md) · [移植维护者 @lcwanderer](https://github.com/lcwanderer)

本分支以 HakiOS 的 `common` 为基础，机型代号为 `venice`。公开的板级配置用于让上游工具识别机型、校验参数和生成表头。它使用单核配置，关闭可选外设和存储写入。这里没有可安装镜像。

## 原生构建

参照[首次安装材料生成说明](bootstrap/README.md)准备本机固件、D93AP 系统卷和原生编译树。下方的测试与此路径分开。

## 从源码运行测试

在 macOS 或 Linux 上安装 Python 3.10 及以上版本、Make、Clang 和支持 ASan、UBSan 的运行库。进入仓库根目录执行以下命令，无需连接手机。

```sh
CC=clang CXX=clang++ make check-venice
```

成功时末行显示 `Venice host checks passed. No device was used.`。命令会核对设备树、产品定义和 defconfig 中的 23 个启动参数，并生成临时头文件。随后分别运行无线、图形、外设、存储、启动菜单五组测试。若本地已有同名导入设备包，请在干净的检出目录运行，避免旧配置遮盖内置描述。

| 目标 | 源码或说明 |
| --- | --- |
| 查看可运行的部分及缺失依赖 | [源码与 75 个定制输入的对应范围](port/README.md) |
| 核实真机结果 | [R1454 验证表](STATUS.zh.md) |
| 检查设备资料与编译参数 | [设备描述](board.dts)、[SoC 参数](soc.dtsi)、[产品配置](product.json)、[初始配置](../../../arch/arm64/configs/venice_first_defconfig) |
| 导入、校验和导出设备资料 | [上游工具调用方法](BUILDING.md) |
| 调试网络或掉帧 | [Wi-Fi 数据与租约处理](port/wlan/README.md)、[渲染队列和缓冲区访问](port/graphics/README.md) |
| 检查其他组件 | [调频、温控、USB、红外与视频](port/peripherals/README.md)、[存储与检查点](port/storage/README.md)、[历史菜单](port/boot/README.md) |

## 提交前

请保留文件原有许可。新增自有设备资料、独立工具和文档采用 MIT，XNU 衍生改动沿用 APSL 2.0，另有标记的文件按各自许可处理。详见[许可说明](../../../NOTICE.md#xiaomi-venice)。

用合成样本重现问题。不要提交固件、签名材料、系统镜像、应用、个人目录、网络身份、设备标识、抓包、截图或原始运行日志。提交前运行 `git diff --cached --check` 和 `bash tools/check-publishable.sh`，并逐项检查待提交文件。请在干净的源码目录中操作，混合开发目录中的忽略文件仍可能被清理命令删除。
