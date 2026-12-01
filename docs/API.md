# BLESync API 参考

BLESync 没有 HTTP 接口。对外接口由三部分组成：

1. **CLI 子命令**（`src/main.cpp` 的 `wmain`）；
2. **命名管道 IPC**（`\\.\pipe\BLESync-WifiForget`）；
3. **Storage 文件布局与快照格式**。

---

## 1. CLI

### 调用形式

```text
BLESync.exe [--help | --install | --uninstall | --status | --capture | --wifi-prune | --wifi-compact | --console]
```

参数名大小写不敏感（源码先 `lower(argv[1])`）。未知参数返回退出码 `2`。

### 子命令

| 命令 | 行为 | 退出码 |
| --- | --- | --- |
| `--help` / `-h` / `/?` / `/h` | 打印中文帮助 | `0` |
| `--install` | 非管理员时通过 UAC 重新提权；安装/更新服务并启动 | 成功 `0`，失败 `1` |
| `--uninstall` | 非管理员时提权；停止并删除服务 | 成功 `0`，失败 `1` |
| `--status` | 输出 `bthserv` 状态、适配器是否已知/已启用 | `0` |
| `--capture` | 以当前权限读取 `Devices` 与 `Keys`，写入快照 | 成功 `0`，失败 `1` |
| `--wifi-prune` | 初始化 Wi-Fi 管理器，处理墓碑后退出 | 初始化失败 `1`，否则 `0` |
| `--wifi-compact` | 按 SSID 收敛 Global 后退出 | `0` |
| `--console` | 前台运行服务工作线程（阻塞） | `0` |
| 无参数 | 作为服务入口；若不在 SCM 中，则提权并执行 `--install` | 见上 |

### 帮助输出（原文）

```text
BLESync - Windows 蓝牙配置持久化服务

用法：
  BLESync.exe --help     显示此帮助
  BLESync.exe /?         显示此帮助
  BLESync.exe --install  安装或更新并启动 BLESync 服务
  BLESync.exe --uninstall 卸载 BLESync 服务
  BLESync.exe --status   显示 Bluetooth 服务和适配器状态
  BLESync.exe --capture 以当前权限捕获 Devices/Keys 快照
  BLESync.exe --wifi-prune 只处理 Wi-Fi 删除墓碑并退出（不扫描不传播）
  BLESync.exe --wifi-compact 按 SSID 收敛 Global，删除同网络的历史变体并退出
  BLESync.exe --console 以前台模式运行服务工作线程

配置文件：BLESync.ini（必须与 EXE 位于同一目录）
服务名：BLESync
服务账户：LocalSystem
```

### `--status` 输出

```text
Bluetooth 服务状态：<SERVICE_STATUS.dwCurrentState>
Bluetooth 适配器已知：是|否
Bluetooth 适配器已启用：是|否
```

### `--wifi-prune` 输出

```text
Wi-Fi tombstones=<墓碑数> global=<Global 数>
```

### `--wifi-compact` 输出

```text
Wi-Fi compact: before=<收敛前> removed=<删除数> after=<收敛后>
```

---

## 2. 命名管道 IPC

### 管道名

```text
\\.\pipe\BLESync-WifiForget
```

- 消息模式：`PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE`；
- 单连接、单消息；
- 安全描述符只允许 `SYSTEM` 与 `Administrators` 连接（`admin_pipe_security()`）。

### 协议

请求（UTF-8，单行）：

```text
forget\t<SSID>
```

- 必须以字面量 `forget` 开头；
- 分隔符是 **制表符** `\t`；
- `SSID` 为 UTF-8 原文，不做转义。

响应（ASCII）：

| 响应 | 含义 |
| --- | --- |
| `OK global=<n>` | 成功删除 Global 副本，`n` 为删除数量 |
| `ERR` | SSID 为空或删除失败 |

服务收到请求后立即调用 `forget_ssid(ssid, global_only=true)`，删除 Global 副本与 pending，不等扫描周期。

### 参考客户端（PowerShell）

```powershell
$pipe = New-Object System.IO.Pipes.NamedPipeClientStream(".", "BLESync-WifiForget", [System.IO.Pipes.PipeDirection]::InOut)
$pipe.Connect(2000)
$writer = New-Object System.IO.StreamWriter($pipe)
$writer.AutoFlush = $true
$writer.Write("forget`t<YOUR_SSID>")
$reader = New-Object System.IO.StreamReader($pipe)
$reader.ReadLine()
```

需要以管理员身份运行才能连接。

---

## 3. Storage 文件布局

```text
<StoragePath>/
├─ registry/
│  ├─ devices.regdata
│  ├─ devices.regdata.backup
│  ├─ keys.regdata
│  └─ keys.regdata.backup
├─ state/
│  ├─ metadata.ini
│  └─ instance.txt          # InstanceId
├─ wifi/
│  ├─ profiles/<sha256>.xml
│  ├─ pending/
│  ├─ tombstones/<sha256>.tombstone
│  └─ metadata.ini
└─ logs/
   ├─ BLESync.log
   └─ BLESync.log.previous
```

### 快照格式

```text
BLESNAP2
FormatVersion=2
RecursiveKeyTree
```

- 树节点：`name`、`values[name] = {type, data}`、`children[name]`；
- 支持 `REG_SZ`、`REG_EXPAND_SZ`、`REG_BINARY`、`REG_DWORD`、`REG_QWORD`、`REG_MULTI_SZ`；
- 写入顺序：`.tmp` → `FlushFileBuffers` → `.backup` → `MoveFileExW` 原子替换。

### `state\metadata.ini`

```ini
[Meta]
Hash=<SHA-256>
Bytes=<载荷字节数>
UpdatedTick=<更新时间>
```

`Hash` 由 Windows CNG `BCrypt*` 对快照载荷计算。

### 墓碑格式

文件名：`<sha256>.tombstone`。内容为简单键值文本：

```text
ssid_hex=<UTF-8 SSID 的十六进制>
expires=<unix 秒>
```

- `ssid_hex` 可选；
- `expires=0` 表示不过期；非 0 时过期后会被移除；
- 合并与传播都会跳过墓碑 hash/SSID。

---

## 4. 配置键（INI）

`BLESync.ini` 与 EXE 同目录。读取顺序与默认值见下表（源码 `load_config`）。

| Section | Key | 类型 | 默认 |
| --- | --- | --- | --- |
| `BLESync` | `StoragePath` | 路径 | EXE 目录下 `BLESyncData` |
| `BLESync` | `ScanInterval` | 整数（最小 1） | `5` |
| `BLESync` | `LogLevel` | 字符串 | `INFO` |
| `BLESync` | `LogSensitiveNames` | 布尔 | `false` |
| `Bluetooth` | `Enabled` | 布尔 | `true` |
| `Bluetooth` | `SyncOnServiceStart` | 布尔 | `true` |
| `Bluetooth` | `SyncOnBluetoothEnable` | 布尔 | `true` |
| `WiFi` | `Enabled` | 布尔 | `true` |
| `WiFi` | `ScanInterval` | 整数（最小 1） | `5` |
| `WiFi` | `SyncOnServiceStart` | 布尔 | `true` |
| `WiFi` | `SyncOnWiFiEnable` | 布尔 | `true` |

布尔解析：`false` / `0` 为假，其余为真；`LogSensitiveNames` 只有 `true` / `1` 为真。
