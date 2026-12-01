# BLESync API Reference

BLESync has no HTTP interface. Its external contracts are:

1. **CLI subcommands** (`wmain` in `src/main.cpp`);
2. **Named-pipe IPC** (`\\.\pipe\BLESync-WifiForget`);
3. **Storage file layout and snapshot format**.

---

## 1. CLI

### Invocation

```text
BLESync.exe [--help | --install | --uninstall | --status | --capture | --wifi-prune | --wifi-compact | --console]
```

Argument names are case-insensitive (the source lowercases `argv[1]`). An unknown argument exits with code `2`.

### Subcommands

| Command | Behavior | Exit code |
| --- | --- | --- |
| `--help` / `-h` / `/?` / `/h` | Print Chinese help | `0` |
| `--install` | Re-elevate via UAC when not elevated; install/update and start the service | `0` on success, `1` on failure |
| `--uninstall` | Re-elevate; stop and delete the service | `0` on success, `1` on failure |
| `--status` | Print `bthserv` state and whether the adapter is known/enabled | `0` |
| `--capture` | Read `Devices` and `Keys` with current privileges and write a snapshot | `0` success, `1` failure |
| `--wifi-prune` | Initialize the Wi-Fi manager, process tombstones, then exit | `1` if init fails, otherwise `0` |
| `--wifi-compact` | Converge Global by SSID, then exit | `0` |
| `--console` | Run the service worker in the foreground (blocking) | `0` |
| No arguments | Service entry; when not launched by SCM, elevates and runs `--install` | see above |

### Help output (verbatim)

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

### `--status` output

```text
Bluetooth 服务状态：<SERVICE_STATUS.dwCurrentState>
Bluetooth 适配器已知：是|否
Bluetooth 适配器已启用：是|否
```

### `--wifi-prune` output

```text
Wi-Fi tombstones=<tombstone count> global=<Global count>
```

### `--wifi-compact` output

```text
Wi-Fi compact: before=<before> removed=<removed> after=<after>
```

---

## 2. Named-pipe IPC

### Pipe name

```text
\\.\pipe\BLESync-WifiForget
```

- Message mode: `PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE`;
- One connection, one message;
- The security descriptor allows only `SYSTEM` and `Administrators` (`admin_pipe_security()`).

### Protocol

Request (UTF-8, single line):

```text
forget\t<SSID>
```

- Must start with the literal `forget`;
- The separator is a **tab** `\t`;
- `SSID` is raw UTF-8 with no escaping.

Response (ASCII):

| Response | Meaning |
| --- | --- |
| `OK global=<n>` | Global copy deleted; `n` is the removed count |
| `ERR` | Empty SSID or deletion failed |

On receipt the service immediately calls `forget_ssid(ssid, global_only=true)`, removing Global copies and pending entries without waiting for a scan cycle.

### Reference client (PowerShell)

```powershell
$pipe = New-Object System.IO.Pipes.NamedPipeClientStream(".", "BLESync-WifiForget", [System.IO.Pipes.PipeDirection]::InOut)
$pipe.Connect(2000)
$writer = New-Object System.IO.StreamWriter($pipe)
$writer.AutoFlush = $true
$writer.Write("forget`t<YOUR_SSID>")
$reader = New-Object System.IO.StreamReader($pipe)
$reader.ReadLine()
```

Run as Administrator to connect.

---

## 3. Storage layout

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

### Snapshot format

```text
BLESNAP2
FormatVersion=2
RecursiveKeyTree
```

- Node: `name`, `values[name] = {type, data}`, `children[name]`;
- Supports `REG_SZ`, `REG_EXPAND_SZ`, `REG_BINARY`, `REG_DWORD`, `REG_QWORD`, `REG_MULTI_SZ`;
- Write order: `.tmp` → `FlushFileBuffers` → `.backup` → `MoveFileExW` atomic replace.

### `state\metadata.ini`

```ini
[Meta]
Hash=<SHA-256>
Bytes=<payload bytes>
UpdatedTick=<update tick>
```

`Hash` is computed over the snapshot payload with Windows CNG `BCrypt*`.

### Tombstone format

Filename: `<sha256>.tombstone`. Content is simple key-value text:

```text
ssid_hex=<hex of the UTF-8 SSID>
expires=<unix seconds>
```

- `ssid_hex` is optional;
- `expires=0` means no expiry; a non-zero value removes the tombstone after expiry;
- Merge and propagation both skip tombstoned hashes/SSIDs.

---

## 4. Configuration keys (INI)

`BLESync.ini` sits next to the EXE. The table follows `load_config` in the source.

| Section | Key | Type | Default |
| --- | --- | --- | --- |
| `BLESync` | `StoragePath` | path | `BLESyncData` under the EXE directory |
| `BLESync` | `ScanInterval` | integer (min 1) | `5` |
| `BLESync` | `LogLevel` | string | `INFO` |
| `BLESync` | `LogSensitiveNames` | boolean | `false` |
| `Bluetooth` | `Enabled` | boolean | `true` |
| `Bluetooth` | `SyncOnServiceStart` | boolean | `true` |
| `Bluetooth` | `SyncOnBluetoothEnable` | boolean | `true` |
| `WiFi` | `Enabled` | boolean | `true` |
| `WiFi` | `ScanInterval` | integer (min 1) | `5` |
| `WiFi` | `SyncOnServiceStart` | boolean | `true` |
| `WiFi` | `SyncOnWiFiEnable` | boolean | `true` |

Boolean parsing: `false` / `0` are false, everything else is true; `LogSensitiveNames` is true only for `true` / `1`.
