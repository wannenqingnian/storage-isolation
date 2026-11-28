# Storage Isolation Rebuild（存储空间隔离重制版）

## 这个软件是干什么的？

这是一个面向 **已 Root Android 设备（Android 11+ / API 30+）** 的**存储空间隔离**独立开源实现，由 **Kotlin + Jetpack Compose 管理端**、**C++17 Root 守护进程（`daemon`）与挂载执行器（`mount-worker`）** 以及 **Zygisk API v5 模块** 组成。

它的核心作用是在**不修改目标应用 APK** 的前提下，为被隔离的应用建立独立的 Linux **挂载命名空间（Mount Namespace）**：
- 把应用原本直接读写的公共存储（`/storage/emulated/<user>` 等多入口别名）隔离映射到该应用的独立隔离空间中，防止应用随意扫描手机公共目录或留下大量杂乱文件夹；
- 通过**白名单、路径映射、只读限制、系统提供程序过滤与文件监视/自动导出**，在隔离前提下精确控制每个应用能看到、能读写和能导出哪些公共目录。

> **独立重制声明**：本项目为从零编写的独立工程，不包含任何闭源原版的源代码或二进制文件，**移除**了付费校验、许可证验证及在线规则/社区提交服务，所有规则与备份均支持本地离线管理。

---

## 功能规划与当前进度

### 一、目标功能（整体规划）

1. **隔离引擎与命名空间接管**：应用启动前由 Zygisk 早期建立挂载隔离（并保留 Daemon 兼容接管），统一管理 `/storage/emulated`、`/mnt/user` 等存储入口视图，支持开机自动恢复策略。
2. **精细化存储访问规则**：支持可访问公共目录白名单（含通配符与排除规则）、目录模板、新装应用自动套用、跨应用共享文件夹、路径映射、通用只读目录、共享 UID 规则同步与多用户独立策略。
3. **系统提供程序与 FUSE 兼容**：覆盖系统媒体库（MediaStore）、下载与外部文档提供程序（SAF）视图过滤，并通过 `FuseFixer` 保证 Android FUSE 环境下的访问稳定性。
4. **文件导出与空间管理**：支持把隔离目录内产生的新文件自动或手动导出回公共存储并刷新媒体库，提供隔离文件浏览、手动迁入与目录占用统计。
5. **文件监视（行为审计）**：记录应用对公共存储的访问、重定向与拦截行为，排除应用自身外部私有目录误报，支持应用/关键字筛选、历史分页与导出。
6. **纯本地离线管理端**：基于 Material 3 / Jetpack Compose 的现代化设置界面，支持本地 `.sisolation` 规则库与运行配置备份恢复、中英双语、主题切换与诊断报告导出。

---

### 二、目前已做完哪些功能

结合当前代码库实现，以下核心功能已落地完成：

- **Root Daemon + Mount Worker + Zygisk API v5 完整链路**
  - 独立 `daemon`（LocalSocket `@yg_storage_isolation` + Protobuf 协议）、独立 `mount-worker`（`setns` 命名空间挂载隔离，支持 6 类存储入口别名一致性与单入口卸载恢复）以及 Zygisk API v5 模块（支持 Magisk 31+ 与 KernelSU + NyaZygisk v2.5+）。
  - 支持多用户规则、保存策略后自动停止受影响应用（排除管理器自身）、`service.sh --restore` 开机恢复。
- **规则与策略能力**
  - 公共目录白名单（支持 `*` / `?` 通配与 `!` 排除规则，排除优先于允许）；
  - **路径映射**（请求目录映射到目标公共目录，最长前缀优先匹配且优先于普通白名单）；
  - **通用只读目录**（同时覆盖挂载层写拒绝与系统媒体/文档提供程序限制）；
  - **目录模板、新装应用自动套用、共享目录、共享 UID 规则同步**；
  - 管理端「共享与高级规则」及本地规则编辑器已全部使用可视化目录选择器（消除手写路径出错）。
- **系统提供程序与 FuseFixer**
  - Zygisk 侧 `provider_hooks` / `DocumentCursor` 过滤媒体、下载与外部文档视图；
  - 集成基于 Dobby 的 `FuseFixer`（`fuse_hooks.cpp`），完成链接器加载校验与线程身份隔离修复。
- **文件导出与空间管理**
  - **自动导出引擎**（`inotify` 监控 + 定时补扫、单次 `/proc/<pid>/fd` 写入者检测、原子拷贝与显式硬链接、`/data/user/0` 软链规范化、删除传播与系统媒体库刷新）；
  - **隔离空间文件管理**（浏览隔离目录、手动迁入、手动导出到公共目录、准备隔离目录、目录占用大小分析）。
- **文件监视（File Monitor）**
  - 优先 `fanotify`、不支持时自动回退 `inotify`，配合 Zygisk `monitor_hooks` 有限 libc 钩子采集；
  - 支持历史记录分页筛选、聚合合并与路径导出，并已**排除应用自身外部私有目录**（`Android/data`、`Android/obb`、`Android/sandbox` 及自身 `Android/media/<pkg>`），避免私有目录读写刷屏或误标为「已隔离」。
- **纯本地管理端与配置备份**
  - 应用列表与图标分页加载、规则库（`.sisolation` 本地导入/导出与审阅标记）、全量配置备份/恢复、主题/动态取色/语言/页面缩放、本地更新检查与诊断报告导出。

---

### 三、还需要哪些功能 / 待完善项

以下能力或边界仍待后续版本持续完善或扩大真机验收范围：

1. **文件监视进程内 Hook 范围精细化**
   - 目前开启「文件监视」时，[monitor_hooks.cpp](zygisk/src/monitor_hooks.cpp) 仍会为非隔离进程中的系统 `.so` 注册 Zygisk PLT Hook。在 Android 16（PAC）及多 Zygisk 模块共存环境下存在交互冲突风险，后续需改为跳过 `/system/` 等系统共享库，或支持仅对选定目标应用注入进程内监视钩子。
2. **多版本与长稳真机验证**
   - 目前已完成 Android 14（API 34 模拟器）与 Android 16（KernelSU + NyaZygisk 真机）的联调验证；仍需要补齐 Android 11–16 跨版本、不同厂商 ROM（如 ColorOS / HyperOS / OnePlus）、共享 UID 双应用真实夹具、支持 `fanotify` 的内核环境，以及长时间高并发读写下的稳定性压测。
3. **规则预设生态与发布分发**
   - 预置常用国产/国际应用推荐本地规则模板包（离线 `.sisolation` 预设），减少用户手动配置成本；
   - 完善 GitHub Actions 自动构建 APK 与双架构 Zygisk 模块 Release 流水线（非 Root 设备下仅靠启动后 Root 接管仍无法消除冷启动竞争窗口，完整能力仍依赖 Root + Zygisk）。
4. **已知操作限制**
   - 跨文件系统移动操作目前按安全策略拒绝并保留源文件，需显式使用复制功能；更新或重刷 Zygisk 模块后需重启设备以加载内存中的新版 Daemon 与 `.so`。

---

## 参考了哪些开源项目与技术依赖

本项目的架构设计、功能实现与底层钩子参考或使用了以下开源项目与技术栈：

| 项目 / 库 | 开源协议 | 参考 / 使用说明 |
| --- | --- | --- |
| [**storage-redirection-x**](https://github.com/Kindness-Kismet/storage-redirection-x) | — | **核心功能设计参考**：参考其 README 所规划的功能矩阵，对齐实现路径映射及最长前缀优先级、白名单通配符 `*`/`?` 与 `!` 排除、通用只读目录、共享 UID 同步、策略修改后停用受影响应用、FuseFixer、多用户与本地设置体系。 |
| [**Magisk / Zygisk API**](https://github.com/topjohnwu/Magisk) | Custom / BSD-like（详见 [zygisk.hpp](zygisk/include/zygisk.hpp)） | **Zygisk 接口标准**：采用官方 `Zygisk API v5` 头文件（`zygisk/include/zygisk.hpp`，Copyright John "topjohnwu" Wu）实现应用进程注入、PLT Hook 注册及 Companion 通信；安装脚本同时兼容 **Magisk 31+** 与 **KernelSU + NyaZygisk v2.5+**。 |
| [**Dobby**](https://github.com/jmpews/Dobby) | Apache-2.0（源码内置于 [third_party/dobby](third_party/dobby)） | **Inline Hook 框架**：用于 `FuseFixer`（[fuse_hooks.cpp](zygisk/src/fuse_hooks.cpp)）的指令级 Hook 与符号解析。 |
| [**Protocol Buffers (`protobuf-lite`)**](https://github.com/protocolbuffers/protobuf) | BSD-3-Clause | **IPC 协议与序列化**：使用 Protobuf `v21.12` / `3.21.12`（`LITE_RUNTIME` 与 `protobuf-javalite`）定义 LocalSocket 通信协议与本地配置文件格式（[isolation.proto](shared/proto/isolation.proto)）。 |
| **AndroidX / Jetpack Compose / Material 3 / Kotlin Coroutines** | Apache-2.0 | **管理端 UI 与异步调度**：依赖清单见 [gradle/libs.versions.toml](gradle/libs.versions.toml)。 |

- **交互与行为参考说明**：整体产品形态与交互流程参考了闭源软件 **Storage Isolation（存储空间隔离，Rikka Apps）** 的公开功能特性；本项目全部代码均为独立重写，与原作者及 Rikka Apps 无任何关联。

---

## 仓库目录结构

```text
.
├── app/                # Android 管理端（Kotlin + Jetpack Compose + Material 3）
├── compatibility/      # 系统能力检测与兼容性适配模块
├── daemon/             # C++17 Root 守护进程（挂载规划、事务状态机、导出引擎、监视服务、文件服务）
├── mount-worker/       # 独立挂载执行器 ELF（mount-worker）
├── zygisk/             # Zygisk API v5 模块源码、FuseFixer、Provider/Monitor Hook 与模块脚本
├── shared/proto/       # Protobuf 协议定义（isolation.proto）
├── third_party/dobby/  # 内置 Dobby Inline Hook 源码
├── scripts/            # 交叉编译、Zygisk ZIP 打包与 Protobuf 生成脚本
├── test-fixtures/      # 测试辅助工程（storage-peer）
└── docs/               # 架构说明（architecture.md）与 IPC 协议规范（protocol.md）
```

---

## 快速构建

1. **环境要求**：JDK 17+、Android SDK（`compileSdk 35` / `minSdk 30` / `targetSdk 35`）、Android NDK（推荐 `28.2.13676358`）、CMake `3.22.1+`。
   > Windows 下若工程目录含中文，建议先建立纯 ASCII 目录联接再构建：
   > `cmd /c "mklink /J D:\ygproj D:\Software\Android\存储空间隔离"`
2. **交叉编译原生二进制（Linux / macOS / WSL）**：
   ```bash
   export ANDROID_NDK_HOME=$ANDROID_HOME/ndk/28.2.13676358
   bash scripts/build-daemon.sh
   ```
   （Windows 下可用 CMake 分别构建 `arm64-v8a` / `x86_64` 后使用 [scripts/package-zygisk.ps1](scripts/package-zygisk.ps1) 打包 Zygisk 模块。）
3. **运行测试与编译管理端 APK**：
   ```powershell
   .\gradlew.bat :app:testDebugUnitTest
   .\gradlew.bat :app:assembleCompact
   ```
4. **详细技术文档**：[架构设计](docs/architecture.md) · [IPC 通信协议](docs/protocol.md)

---

## 开源协议

本项目主体源码基于 **Apache License 2.0** 开源（见 [LICENSE](LICENSE)），第三方组件遵循其各自所属开源协议。
