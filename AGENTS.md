<!-- SPDX-License-Identifier: MIT -->
# HakiOS · Xiaomi 18 Agent 指南

适用于本仓库的 `venice` 分支。维护者为 [@lcwanderer](https://github.com/lcwanderer)。从[首页](README.md)确认机型，从[部署指南](device/xiaomi/venice/DEPLOY.md)选择路径。以下命令都在仓库根目录执行。

<a id="prompt"></a>
## 给 Agent 的提示词

复制下面一段到 Codex、Antigravity 或其他开发助手。只想检查源码时使用第一段。需要准备系统文件时再附上第二段。

> 接手 lcwanderer/hakios-xnu-kernel 的 venice 分支。先阅读 AGENTS.md 和 device/xiaomi/venice/DEPLOY.md，核对当前提交和本地改动。运行 make check-venice，再用 check_ios.py integration . 判断有哪些集成文件。报告源码测试、缺失项和下一步。使用现有目录，不覆盖我的改动。本次只在电脑上操作，不连接手机。

> 继续准备 iPhone17,1 / D93AP 的 iOS 27.3（24C69）。先检查我指定的 IPSW 或默认下载目录。若没有文件，按部署指南从 Apple 下载完整包。我同意下载约 13.22 GB。核对长度、SHA-256、BuildManifest 和机型。通过后检查解包环境与空间，在仓库外的新目录解包，核对文件布局。已有可用目录时先验证再复用。不要刷写或启动设备。最后列出可复现的命令、实际通过的阶段和待补的输入。

## 原生源码构建任务

> 阅读 device/xiaomi/venice/bootstrap/README.md 和 native/sources.json。输入齐全时用 device/xiaomi/venice/bootstrap/build_local.py 进行单核调试构建。分阶段操作时，以本地 IPSW 和我提供的原厂输入开始，用 first_install.py prepare 准备新目录。若已有含 ExclaveOS 的解包目录则用 --ios。只有 IPSW 时先生成 System，完整输入齐备后再生成 unixnu 镜像、配套头文件、内核和 Boot。按实际结果报告首个失败步骤和所缺的文件，不要把两套不同安装生成的 Data、内核和启动文件混用。仅操作电脑上的新目录，不接触手机。

[原生构建工具](device/xiaomi/venice/bootstrap/README.md)与历史 v520 工程是两个入口。`check_ios.py integration` 只列出历史工程的依赖，不要用它阻止公开源码的构建。新增原生路径尚未验收。没有完整的 EFI 和新机安装、恢复工具时，不得将输出视为可刷写文件。

## 第一次进入仓库

```sh
git branch --show-current
git rev-parse --short=12 HEAD
git status --short
python3 --version
CC=clang CXX=clang++ make check-venice
python3 -B device/xiaomi/venice/check_ios.py integration .
```

- 如当前分支、工程或机型不符，先说明差异。不要自动切换分支、重置工作树、删除忽略文件或覆盖原始回执。
- `make check-venice` 在电脑上运行。构建配置见[设备入口](device/xiaomi/venice/README.md)，专项测试见[源码索引](device/xiaomi/venice/port/README.md)。
- 最后一条在纯公开仓库中应返回非零和缺失清单。将其列为真机部署的缺失依赖。即使缺少真机工具，仍可完成独立的源码测试与用户请求的镜像准备。

## 选择下一步

| 用户目标 | 操作 | 完成依据 |
| --- | --- | --- |
| 编译和验证源码 | [主机测试](device/xiaomi/venice/START_CN.md) | 命令退出码为零，五组测试都运行过 |
| 准备恢复包 | [下载](device/xiaomi/venice/DEPLOY.md#download)并[校验](device/xiaomi/venice/DEPLOY.md#verify) | `IPSW_OK iPhone17,1 D93AP 27.3 24C69` |
| 生成解包目录 | 先检查 Bash、7z、ipsw 和磁盘空间，按[解包步骤](device/xiaomi/venice/DEPLOY.md#unpack)操作 | 解包进程成功且 `LAYOUT_OK`。仅凭文件名、目录存在或下载完成不能判定通过 |
| 复核完整工程 | [核对材料、链接清单与候选](device/xiaomi/venice/DEPLOY.md#integration) | `INTEGRATION_FILES_PRESENT` 只说明入口文件存在。再检查清单解析与候选核验结果 |
| 首次安装 | 确认是否有本机专用安装器、备份和恢复方案 | 默认公开树缺少安装器，明确指出还缺哪些文件，不要套用别的机型命令 |
| 已部署手机测试 | 仅在用户明确要求相应真机操作时，按[RAM 启动流程](device/xiaomi/venice/DEPLOY.md#device)核对 | 独立记录实际显示、交互、功能和返回结果，不用旧回执代替新验证 |

## 设备与隐私边界

- 目标手机为 Xiaomi 18 标准版 `venice / M261DB`。iPhone 型号仅标识 Apple 系统文件的来源。IPSW 不能直接交给小米引导器。
- 默认不访问设备。一次只允许一个试验控制设备。禁止把下载授权视为刷写、切槽、修改 GPT 或初始化存储的授权。保留原厂启动环境、温控和恢复路径。
- 保持 IPSW、解包目录、厂商固件、签名材料、用户应用和真机原始记录在仓库之外。不输出账号、主机个人路径、设备序列号、网络身份、凭据或密钥。
- 修改代码时用合成数据添加针对性测试。提交前检查 `git diff --cached --check` 和 `bash tools/check-publishable.sh`，核对具体文件清单，遵守[贡献指南](CONTRIBUTING.md)及[原有许可](NOTICE.md#xiaomi-venice)。

## 交接格式

报告提交号、实际执行的步骤和退出状态，分别列出源码测试、IPSW 校验、解包、离线构建、真机启动与返回。没有运行的写“未运行”。遇到失败时给出首个有效错误、缺少的相对路径和下一步。R1454 的结果仅供[历史对照](device/xiaomi/venice/STATUS.zh.md)。
