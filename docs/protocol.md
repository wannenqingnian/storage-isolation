# IPC 协议规范

版本：1
状态：已实现并通过单元测试（daemon 侧 C++ 与 app 侧 Kotlin）

## 1. 传输层

| 项目 | 值 |
| --- | --- |
| 传输 | Android `LocalSocket`，抽象命名空间 |
| Socket 名 | `yg_storage_isolation`（内核路径为 `@yg_storage_isolation`） |
| 复用 | 单连接，请求/响应串行 |
| 帧格式 | `uint32` 小端长度前缀 + 负载字节 |

```
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+---------------------------------------------------------------+
|                        payload length (LE)                     |
+---------------------------------------------------------------+
|                        payload bytes ...                      |
```

- 最大负载：`4 MiB`（`Protocol.MAX_FRAME_BYTES` / `yg::core::kMaxFrameSize`）。
- 超过上限的帧会被**立即拒绝**并断开连接，不会被缓冲。
- 长度前缀为 0 表示空负载，属于合法帧。

## 2. 鉴权

daemon 在 `accept4()` 之后立即用 `getsockopt(SO_PEERCRED)` 取对端身份。

允许连接的用户：

| uid | 说明 |
| --- | --- |
| `0` | root |
| daemon 自身 uid | 自检 |
| `--manager-uid` 指定值 | 管理端应用 |

不在白名单内的连接被**静默关闭**（不回复、不打印可探测的日志）。

`--manager-uid` 由管理端在启动 daemon 时传入，取值为应用自身 uid。

> 与原版的差异：原版 daemon 同样使用 `SO_PEERCRED`，但只区分 root 与
> 非 root（daemon 字符串证据 `not from uid 0`）。本项目保留 uid 白名单，
> 便于后续支持多用户与多实例。

## 3. Envelope

所有消息共用一个信封，定义见 `shared/proto/isolation.proto`。

| 字段 | 编号 | 类型 | 说明 |
| --- | --- | --- | --- |
| `protocol_version` | 1 | `uint32` | 固定为 `1` |
| `request_id` | 2 | `uint64` | 请求方分配，响应必须原样回填；服务端推送为 `0` |
| `type` | 3 | `MsgType` | 消息类型 |
| `status` | 4 | `Status` | 仅响应有意义 |
| `error_message` | 5 | `string` | 错误描述 |
| `payload` | 6 | `bytes` | 类型对应的子消息序列化结果 |

### 3.1 消息类型

| 值 | 名称 | 方向 | 负载 | 状态 |
| --- | --- | --- | --- | --- |
| 1 | `MSG_HELLO` | C→S | `HelloRequest` | 已实现 |
| 2 | `MSG_HELLO_ACK` | S→C | `HelloAck` | 已实现 |
| 3 | `MSG_PING` | C→S | `Ping` | 已实现 |
| 4 | `MSG_PONG` | S→C | `Pong` | 已实现 |
| 5 | `MSG_GET_STATUS` | C→S | `ServiceStatusRequest` | 已实现 |
| 6 | `MSG_STATUS` | S→C | `ServiceStatus` | 已实现 |
| 20 | `MSG_APPLY_ISOLATION` | C→S | `ApplyIsolationRequest` | 已实现 |
| 21 | `MSG_REMOVE_ISOLATION` | C→S | `RemoveIsolationRequest` | 已实现 |
| 22 | `MSG_LIST_POLICIES` | C→S | — | 预留 |
| 30 | `MSG_EVENT` | S→C | `Event` | 第三步导出事件已实现 |
| 31 | `MSG_EVENT_ACK` | C→S | `EventAck` | 已实现，单向确认，无响应 |
| 40 | `MSG_EXPORT_START` | C→S | `ExportEngineConfig` | 已实现，响应 `ExportControlReply` |
| 41 | `MSG_EXPORT_STOP` | C→S | `ExportEngineConfig` | 已实现，响应 `ExportControlReply` |
| 42 | `MSG_EXPORT_STATUS` | C→S | 空 | 已实现，响应 `ExportControlReply` |
| 50 | `MSG_MONITOR_START` | C→S | `MonitorConfig` | 已实现，响应 `MonitorControlReply` |
| 51 | `MSG_MONITOR_STOP` | C→S | 空 | 已实现 |
| 52 | `MSG_MONITOR_STATUS` | C→S | 空 | 已实现 |
| 53 | `MSG_MONITOR_EVENTS` | C→S | `MonitorReadRequest` | 已实现，响应 `MonitorReadReply`；详见第四步记录 |

### 3.2 状态码

| 值 | 名称 | 含义 |
| --- | --- | --- |
| 0 | `STATUS_OK` | 成功 |
| 1 | `STATUS_ERROR` | 内部错误 |
| 2 | `STATUS_UNAUTHORIZED` | 未授权 |
| 3 | `STATUS_UNSUPPORTED_VERSION` | 协议版本不匹配 |
| 4 | `STATUS_BUSY` | 忙 |
| 5 | `STATUS_TIMEOUT` | 超时 |
| 6 | `STATUS_BAD_REQUEST` | 请求非法 |

## 4. 消息定义

```protobuf
message HelloRequest {
  string client_name = 1;
  string client_version = 2;
  uint32 min_protocol_version = 3;
}

message HelloAck {
  uint32 protocol_version = 1;
  string daemon_version = 2;
  bool authorized = 3;
}

message Ping  { int64 client_time_ms = 1; }
message Pong  { int64 client_time_ms = 1; int64 daemon_time_ms = 2; }

message ServiceStatusRequest {}

message ServiceStatus {
  string daemon_version = 1;
  int64 uptime_ms = 2;
  uint32 active_connections = 3;
  uint64 events_pending = 4;
}
```

## 5. 请求时序

```mermaid
sequenceDiagram
    participant C as 客户端
    participant S as daemon
    C->>S: connect(@yg_storage_isolation)
    Note over S: SO_PEERCRED 校验 uid
    C->>S: MSG_HELLO(HelloRequest)
    S-->>C: MSG_HELLO_ACK(HelloAck)
    C->>S: MSG_PING(Ping)
    S-->>C: MSG_PONG(Pong)
    C->>S: MSG_GET_STATUS(ServiceStatusRequest)
    S-->>C: MSG_STATUS(ServiceStatus)
```

## 6. 错误处理规则

| 场景 | daemon 行为 |
| --- | --- |
| 帧长度超限 | 关闭连接，不回复 |
| Envelope 解析失败 | 回复 `STATUS_BAD_REQUEST`，`type=MSG_UNKNOWN` |
| `protocol_version` 不匹配 | 回复 `STATUS_UNSUPPORTED_VERSION`，回填 `request_id` |
| 未知消息类型 | 回复 `STATUS_BAD_REQUEST`，`type` 与请求一致 |
| 负载解析失败 | 回复 `STATUS_BAD_REQUEST` |
| 客户端待写缓冲超过 1 MiB | 关闭连接（防止内存无界增长） |
| 连接空闲超过 300 秒 | 关闭连接 |

客户端行为：

- 请求响应之间可插入 `MSG_EVENT`（`request_id=0`）；客户端处理并确认后继续等待原响应；
- 其他消息的 `request_id` 必须与响应一致，否则视为协议错误并抛 `IOException`；
- 非 `STATUS_OK` 的响应抛出 `DaemonException`，携带 `status` 与 `error_message`；
- 底层读取设置 socket 超时，上层另有协程超时；超时或分帧失败后关闭连接再重连。

## 7. 重复请求与幂等

第一步实现的三个请求（`HELLO`/`PING`/`GET_STATUS`）都是幂等的。
第二步引入的 `MSG_APPLY_ISOLATION` 会带 `transaction_id`，daemon 按
`transaction_id` 去重：同一个 `transaction_id` 重复提交时返回首次的结果，
不重复执行挂载。

## 8. 事件推送（第三步导出已接入）

服务端推送使用 `type=MSG_EVENT`，`request_id=0`。客户端收到后必须回
`MSG_EVENT_ACK`，daemon 在收到 ack 前保留事件。事件队列有界，超出时
丢弃最旧事件并增加 `ExportMetrics.events_dropped`；`ServiceStatus.events_pending`
是当前待确认通知数量。新连接重放待确认通知，daemon 重启后不保留。
通知确认必须使用 `request_id=0` 和非零 `event_id`，不返回响应。
导出事件字段及接口行为见 [第三步验证记录](step3-verification.md)。

## 9. 安全约束

- **daemon 不接受任意 shell 命令**。协议中没有任何「执行命令」类型。
  所有能力都是固定的结构化操作。
- 鉴权在连接建立时完成，基于内核提供的 `SO_PEERCRED`，不可被客户端伪造。
- 消息长度有上限，避免内存耗尽。
- 未授权连接静默丢弃，不泄露 daemon 存在性。

## 10. 第六步管理接口（daemon 0.6.0）

| 类型 | 请求 | 响应 |
| --- | --- | --- |
| `MSG_MANAGER_RULES` (60) | 空 | `ManagerRules`：规则、原文及模块安装信息 |
| `MSG_MANAGER_SAVE_RULES` (61) | `ManagerSaveRules`：原文与新规则 | `ManagerRules` |
| `MSG_MANAGER_FILES` (62) | `ManagerFileRequest` | `ManagerFiles`：目录分页或有界文件预览 |
| `MSG_MANAGER_RUNTIME` (63) | 空 | `ManagerRuntime`：最多 512 个应用进程及实际隔离检测 |

保存使用 `expected_raw` 比较当前原文，冲突时拒绝覆盖；规则以 root:root 0600 临时文件加 rename 提交。
文件接口只读，根目录限制为指定用户的公共存储或包隔离空间，逐级拒绝符号链接，
每页最多 128 项，预览最多 64 KiB。进程隔离检测比较目标进程存储视图与隔离目录的设备号及 inode。

`ExportControlReply` 与 `MonitorControlReply` 新增 `active_config`，运行时返回实际配置，
便于界面区别本地保存值与服务当前运行值。`ManagerBackup` 是版本为 1 的本地配置备份格式，
通过 Android 系统文件选择器读写，不是 daemon 远程文件写入接口。

## 11. 监视增强（daemon 0.7.0）

- `MSG_MONITOR_HISTORY` (54)：`MonitorReadRequest` → `MonitorReadReply`，按序号倒序，
  `before_sequence` 为排他游标；每次最多 128 条，默认 100，`has_more` 表示仍有符合条件的旧记录。
- 过滤字段：路径关键词、应用黑白名单、排除应用自身文件、结果及操作类型。筛选在服务端执行。
- `MSG_MONITOR_CLEAR` (55)：空请求 → `MonitorControlReply`，清除全服务持久化历史但保留序号水位。
- 原 `MSG_MONITOR_EVENTS` (53) 保持顺序增量语义，未改成倒序历史接口。
- `MonitorRecord` 新字段记录应用包名、真实调用名、errno、成功、隔离视图、重命名目标和隔离映射。
  `operation` 为空的目录通知不能解释成一次调用的结果；应用内队列也不声明为内核可信审计。
- `ManagerBackup.monitor_filter` 保存筛选条件。持久化历史不包含在配置备份内。
