# 架构设计

本文档描述 Storage Isolation Rebuild V1.1 的总体架构。所有设计决策都标注了
依据来源，证据分级见 `docs/evidence-policy.md`。

下列流程图保留最初设计。第六步当前管理端采用 `ManagerState + 协程`，以
`AtomicFile + Protobuf` 保存导出和监视配置，以管理 IPC 原子保存 Zygisk 规则；
没有引入 Room。界面启用隔离保存的是下次应用启动规则，实际自动挂载由第五步
Zygisk 模块执行；第二步即时挂载协议仍保留。当前实现及边界见
[第六步验证记录](step6-verification.md)。

## 1. 总体架构

```mermaid
graph TB
    subgraph APP["Android 管理端 (Kotlin / Compose)"]
        UI["UI 层<br/>应用列表 / 规则 / 状态 / 浏览器 / 日志"]
        VM["ViewModel + 协程"]
        IPC1["IPC 客户端<br/>LocalSocket + Protobuf"]
        DB[("Room 数据库<br/>规则 / 状态 / 日志")]
        MS["MediaScanner<br/>图库刷新"]
    end

    subgraph ROOT["ROOT 空间"]
        DAEMON["Storage Daemon<br/>C++ / epoll / Protobuf"]
        MW["Mount Worker<br/>独立进程 / setns"]
        EE["Export Engine<br/>inotify + 原子复制"]
        ME["Monitor Engine<br/>fanotify / inotify"]
    end

    subgraph ZY["Zygisk 模块 (可选增强)"]
        ZM["preAppSpecialize<br/>早期身份识别"]
        ZC["postAppSpecialize<br/>状态通知"]
    end

    UI --> VM
    VM --> IPC1
    VM --> DB
    VM --> MS
    IPC1 <-->|"抽象命名空间 socket<br/>@yg_storage_isolation"| DAEMON
    DAEMON --> MW
    DAEMON --> EE
    DAEMON --> ME
    MS -.->|"媒体库可见性"| DB
    ZM -.->|"启动协调<br/>带超时"| DAEMON
    ZC -.->|"隔离完成通知"| DAEMON
    DAEMON -->|"隔离状态"| IPC1
```

### 关键设计决策

| 决策 | 选择 | 依据 |
| --- | --- | --- |
| IPC 传输 | LocalSocket + Protobuf | 项目规格要求第一版优先；原版同样使用 Unix domain socket（`storage_redirect_server`） |
| Socket 命名空间 | 抽象命名空间（`@yg_storage_isolation`） | 无需文件系统权限，进程退出自动消失；原版用 `--socket-address=%s` 传参 |
| 客户端鉴权 | `SO_PEERCRED` + uid 白名单 | 原版 daemon 使用 `getsockopt` 与 `not from uid 0` 字符串；Linux 原生支持，无额外依赖 |
| 协议版本 | Envelope 携带 `protocol_version` | 版本不匹配时返回 `STATUS_UNSUPPORTED_VERSION`，快速失败而非误解负载 |
| 消息编解码 | Protobuf 3.21.12（生成代码入库） | 生成代码随仓库提交，构建期不需要 protoc；app 侧用 javalite |
| 挂载执行 | 独立 Mount Worker 进程 | 原版 `sub_60C8` 在 daemon 进程内 `setns`，多线程下会污染线程的 fs 结构；见 §5 |
| 框架 | 无（daemon 不引入 gRPC 等框架） | 资源预算要求 daemon 空闲 PSS ≤ 12 MiB |

## 2. 模块依赖图

```mermaid
graph LR
    subgraph L1["表现层"]
        UI
    end
    subgraph L2["通信层"]
        IPC["ipc: FrameCodec / DaemonConnection"]
    end
    subgraph L3["平台层"]
        COMPAT["compatibility: 能力探测"]
    end
    subgraph L4["原生层 (C++)"]
        PROTO["core: protocol / framing / dispatcher"]
        POSIX["posix: server (epoll)"]
        POLICY["core: policy engine"]
        MOUNT["core: mount engine"]
        TRANS["core: transaction"]
        EXPORT["export: engine"]
        MON["monitor: engine"]
    end

    UI --> IPC
    UI --> COMPAT
    IPC --> PROTO
    POSIX --> PROTO
    POSIX --> POLICY
    POLICY --> MOUNT
    MOUNT --> TRANS
    EXPORT --> PROTO
    MON --> PROTO
```

**约束**：任何模块不得直接读写其他模块的内部状态。跨模块只允许：

1. 通过 Protobuf 消息（跨进程）。
2. 通过 `core/` 内的纯函数接口（同进程、单向依赖）。

`core/` 不依赖 `posix/`；`posix/` 依赖 `core/`。这条方向在 CMake 中通过
target 依赖保证。

## 3. 数据流

### 3.1 应用请求隔离规则（第二步）

```mermaid
sequenceDiagram
    participant U as 用户
    participant UI as UI 层
    participant DB as Room
    participant C as IPC 客户端
    participant D as Daemon
    participant P as Policy Engine
    participant W as Mount Worker
    participant T as Transaction Manager

    U->>UI: 选择应用并启用隔离
    UI->>DB: 写入规则
    UI->>C: MSG_APPLY_ISOLATION
    C->>D: Envelope(ApplyPolicy)
    D->>P: 校验规则合法性
    P->>T: 创建事务 (PREPARED)
    T->>W: fork/exec worker
    W->>W: setns(目标 ns) → mount → 验证
    W-->>T: 结果
    T->>T: VERIFYING → COMMITTED
    T-->>D: 事务结果
    D-->>C: Envelope(ApplyPolicyResult)
    C-->>UI: 更新状态
```

### 3.2 文件导出（第三步）

```mermaid
sequenceDiagram
    participant APP as 被隔离应用
    participant M as Monitor/Export Engine
    participant FS as 隔离目录
    participant PUB as 公共目录
    participant SC as MediaScanner (Android 侧)

    APP->>FS: 写入文件
    FS-->>M: inotify IN_CLOSE_WRITE
    M->>M: 防循环去重
    M->>PUB: 原子复制 (tmp + fsync + rename)
    M-->>SC: 请求图库刷新
```

## 4. 进程生命周期

```mermaid
stateDiagram-v2
    [*] --> AppStart: 用户打开应用
    AppStart --> DaemonStart: 请求 root 启动
    DaemonStart --> Listening: socket 创建成功
    DaemonStart --> Failed: 启动失败
    Listening --> Handshake: 客户端 MSG_HELLO
    Handshake --> Listening: 版本协商通过
    Listening --> Busy: 处理 MSG_APPLY_ISOLATION
    Busy --> Listening: 事务结束
    Listening --> IdleTimeout: 客户端无流量
    IdleTimeout --> Listening: 关闭连接
    Listening --> [*]: SIGTERM / 卸载模块
```

**daemon 启动序列**（与原版对照）：

| 步骤 | 本项目 | 原版 8.8.1 |
| --- | --- | --- |
| 二进制位置 | APK `lib/<abi>/libdaemon.so` | APK `assets/<abi>/daemon` |
| 提权方式 | `su -c` | Shizuku `IShizukuService.newProcess` |
| 释放目录 | 应用私有 `filesDir/daemon` | 应用私有 `filesDir` |
| socket | `@yg_storage_isolation` | `--socket-address=%s` |
| 鉴权 | `SO_PEERCRED` uid 白名单 | `getsockopt` + uid 检查 |

## 5. Mount Namespace 隔离引擎

### 5.1 为什么必须有独立 Mount Worker

`setns(2)` 会改变**调用线程**的 mount namespace。在多线程进程中调用它：

- 受影响的是调用线程本身，不是整个进程；
- 内核会为线程复制 `fs_struct`，但共享 `CLONE_FS` 的线程之间存在约束；
- 在线程池中执行跨 APP 的 `setns`，一次调用失败可能污染后续所有请求。

原版在 daemon 进程内直接调用 `setns`（`sub_60C8`，反编译证据见
`docs/original-8.8.1-analysis.md`）。本项目改为：

```mermaid
graph LR
    D["Daemon"] -->|"fork/exec"| W1["Mount Worker #1"]
    D -->|"fork/exec"| W2["Mount Worker #2"]
    W1 --> N1["目标进程 ns"]
    W2 --> N2["目标进程 ns"]
```

每个 Mount Worker：

1. 单线程，一次只处理一个任务；
2. 打开 `/proc/<pid>/ns/mnt`；
3. 校验 namespace inode 与目标进程一致（防 PID 重用）；
4. `setns()` 进入目标 namespace；
5. 设置传播属性（`MS_SLAVE` 或 `MS_PRIVATE`，按实测挂载树决定）；
6. 执行 bind mount；
7. 校验 `/proc/<pid>/mountinfo`；
8. 返回结果后进程退出，释放全部资源。

### 5.2 进程身份与 PID 重用

```mermaid
graph TD
    A["收到 pid"] --> B["pidfd_open"]
    B -->|"成功"| C["读取 /proc/pid/stat 的 starttime"]
    B -->|"失败"| D["回退: 读取 starttime + uid + ns inode"]
    C --> E["复核 ns inode 与目标一致"]
    D --> E
    E --> F{"一致?"}
    F -->|是| G["允许 setns"]
    F -->|否| H["拒绝: PID 可能已重用"]
```

### 5.3 挂载事务状态机

```mermaid
stateDiagram-v2
    [*] --> PREPARED: 创建事务
    PREPARED --> APPLYING: worker 开始执行
    APPLYING --> VERIFYING: mount 调用返回
    VERIFYING --> COMMITTED: mountinfo 校验通过
    VERIFYING --> ROLLBACK_REQUIRED: 校验失败
    APPLYING --> ROLLBACK_REQUIRED: mount 调用失败
    ROLLBACK_REQUIRED --> ROLLED_BACK: 撤销本事务创建的挂载
    COMMITTED --> [*]
    ROLLED_BACK --> [*]
```

**回滚原则**：只撤销本事务自己创建的挂载点。实现上记录每个成功挂载的
挂载 ID（`/proc/self/mountinfo` 的 mount ID 字段），回滚时按 ID 匹配，
绝不按路径盲目 `umount`。

### 5.4 MS_SLAVE 与 MS_PRIVATE 的选择

`MS_SLAVE` 与 `MS_PRIVATE` 的区别在于**传播方向**：

| 属性 | 子挂载能否向父传播 | 父挂载变化能否影响子 | 适用场景 |
| --- | --- | --- | --- |
| `MS_SHARED` | 能 | 能 | 默认共享组 |
| `MS_SLAVE` | 不能 | 能 | 需要接收父更新，但不希望自己的修改外泄 |
| `MS_PRIVATE` | 不能 | 不能 | 完全隔离 |

隔离场景的目标是：**目标 APP 的挂载变化不能影响其他 APP**，同时
**外部存储的动态挂载（如 FUSE 重新挂载）仍然要可见**。

因此默认策略是：

1. 先对 `/storage` 执行 `MS_SLAVE`，保留接收父级传播的能力；
2. 在目标 namespace 内对需要隔离的子树按需执行 `MS_PRIVATE`；
3. 用 `/proc/<pid>/mountinfo` 验证外部存储挂载仍可见。

这一策略需要真机验证（第七步），本步骤仅实现机制与验证工具。

## 6. 隔离目录设计

原版使用 `/storage/emulated/<user>/Android/data/<pkg>`（daemon 字符串证据）。
该路径位于待覆盖的挂载点内部，存在「源路径被覆盖后不可达」的顺序问题。

本项目对比三种方案：

| 方案 | 优点 | 风险 |
| --- | --- | --- |
| A. `/storage/emulated/<u>/Android/data/<pkg>` | 与原版一致，路径语义清晰 | 位于挂载点内部，需严格保证挂载顺序 |
| B. `/data/adb/storage-isolation/<pkg>` | 完全在挂载树之外，不受覆盖影响 | 属于 root 目录，普通应用无法访问；需额外 bind |
| C. `/data/media/<u>/Android/data/<pkg>` | 位于真实数据卷 | 多用户与 FUSE 行为需验证 |

**第一步选定方案 B 作为隔离数据根目录**，方案 A 仅作为白名单穿透的目标
路径。理由：隔离数据根必须与「待覆盖的挂载点」解耦，否则任何一次挂载失败
都会让用户数据不可达。

具体目录布局（第二步实现）：

```
/data/adb/storage-isolation/
├── isolated/<user>/<package>/          # 每个被隔离 APP 的独立根目录
│   └── Android/data/<package>/         # 对齐标准 Android/data 布局
├── shared/<user>/<package>/            # 跨 APP 共享目录
└── export/<user>/<package>/            # 导出引擎的目标目录
```

权限与上下文：

- 属主 `root:root`，模式 `0700`，由 daemon 在 root 上下文创建；
- SELinux 上下文跟随 `/data/adb`（`magisk`/`su` 域），普通应用无法直接遍历；
- 挂载到目标 namespace 后，目标 APP 通过 bind mount 看到自己的目录。

## 7. 路径兼容

挂载点不写死，运行时从 `/proc/self/mountinfo` 探测：

```mermaid
graph TD
    A["读取 /proc/self/mountinfo"] --> B["收集 emulated 挂载点"]
    B --> C{"存在 /mnt/pass_through?"}
    C -->|是| D["优先 pass_through"]
    C -->|否| E{"存在 /mnt/runtime?"}
    E -->|是| F["使用 runtime 默认路径"]
    E -->|否| G["使用 /storage/emulated"]
    D --> H["验证挂载可见性"]
    F --> H
    G --> H
```

候选路径（按优先级）：

1. `/mnt/pass_through/<user>/emulated/<user>`
2. `/mnt/runtime/default/emulated/<user>`
3. `/mnt/runtime/write/emulated/<user>`
4. `/mnt/user/<user>/emulated/<user>`
5. `/storage/emulated/<user>`

原版 daemon 中这组路径全部硬编码（见分析报告的「挂载点矩阵」），且
`media provider without MOUNT_PASS_THROUGH, ?!` 说明它对 MediaProvider 挂载
缺失有专门处理。

## 8. 白名单穿透

白名单以「目录」为单位做 bind mount，穿透到隔离目录内的同名路径：

```
隔离目录/Android/data/<pkg>/
├── DCIM/        <- 来自 /storage/emulated/<u>/DCIM 的 bind
├── Download/    <- 来自 /storage/emulated/<u>/Download 的 bind
└── 其他         <- 隔离目录自身
```

安全要求：

- 路径必须规范化后位于白名单根目录内（防 `../` 穿越）；
- 源路径必须是已存在的目录，且不能是符号链接（用 `lstat` 校验）；
- 同一目标不得重复挂载（挂载表去重）；
- 白名单条目之间的挂载顺序按路径长度升序，保证父目录先于子目录。

## 9. 资源预算

| 组件 | 目标 PSS | 状态 |
| --- | --- | --- |
| Daemon 空闲 | ≤ 12 MiB | 设计目标，待真机实测 |
| Daemon 负载 | ≤ 20 MiB | 设计目标，待真机实测 |
| Monitor Engine | ≤ 32 MiB | 设计目标，待真机实测 |
| Zygisk 单进程增量 | ≤ 1 MiB | 设计目标，待真机实测 |

这些是**设计目标**，不是实测结果。真机测量在第七步进行，未测量的项目
在功能对照表中一律标记为「未验证」。
