<div align="center">
<h1>BLESync</h1>
<p>以 LocalSystem 运行的 Windows 蓝牙/Wi-Fi 配置持久化服务：跨系统共享配对状态，兼容冰点还原类磁盘保护</p>
<img alt="C++" src="https://img.shields.io/badge/C%2B%2B-17-00599C?logo=cplusplus&logoColor=white"> <img alt="MinGW" src="https://img.shields.io/badge/Toolchain-MinGW--w64-8A2BE2"> <img alt="Service" src="https://img.shields.io/badge/Windows-LocalSystem%20Service-0078D6?logo=windows&logoColor=white"> <img alt="Platform" src="https://img.shields.io/badge/Platform-Windows%2010%20%7C%2011-555"> <img alt="License" src="https://img.shields.io/badge/License-Not%20Provided-lightgrey">
</div>

<p align="center">
🇨🇳 <a href="./README.md">简体中文</a> | 🇺🇸 <a href="./README.en.md">English</a>
</p>

## 目录

- [简介](#简介)
- [特性](#特性)
- [环境要求](#环境要求)
- [安装](#安装)
- [快速开始](#快速开始)
- [使用说明](#使用说明)
- [工作原理](#工作原理)
- [API 参考](#api-参考)
- [配置](#配置)
- [项目结构](#项目结构)
- [常见问题](#常见问题)
- [贡献](#贡献)
- [许可证](#许可证)

## 简介

**BLESync** 是一个 Windows 服务，用 `LocalSystem` 权限读取经过筛选的蓝牙注册表状态，保存到非系统分区（或冰点还原的解冻分区），并在需要时写回。目标场景有两个：

1. 同一物理蓝牙适配器被两个 Windows 安装共用时，共享配对记录与认证材料；
2. 在冰点还原等硬盘保护环境下，把蓝牙配对状态持久化到不受保护的存储分区。

当前实现同步两个注册表区域：

```text
HKLM\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters\Devices
HKLM\SYSTEM\CurrentControlSet\Services\BTHPORT\Parameters\Keys
```

`Keys` 含配对认证材料，因此服务必须以 `LocalSystem` 运行。程序不会把密钥写入日志，也不会修改原注册表权限。

以下 PnP/设备接口区域**不会被机械复制**：

```text
HKLM\SYSTEM\CurrentControlSet\Enum\BTH
HKLM\SYSTEM\CurrentControlSet\Enum\BTHENUM
HKLM\SYSTEM\CurrentControlSet\Control\DeviceClasses
```

它们包含当前 Windows 安装生成的实例与驱动状态，盲目复制可能导致设备实例冲突。

> [!WARNING]
> 本服务会写入 `HKLM\SYSTEM` 下的蓝牙配对数据，并安装以 `LocalSystem` 自动启动的 Windows 服务。操作前请备份注册表与 Storage 目录；不要在共享或不受控的机器上运行。跨系统恢复是否成功取决于 Windows 版本、驱动、适配器地址与设备协议，必须先按 `docs/BluetoothRegistryAnalysis.md` 做差分实验。

## 特性

| 模块 | 能力 |
| --- | --- |
| 蓝牙持久化 | `Devices` / `Keys` 递归快照、备份、SHA-256 校验、原子替换 |
| 蓝牙镜像 | 首次建立基线；稳定本地增加/删除发布到 Storage；冲突保留本地并记录 |
| 蓝牙恢复 | 仅在本地与 Storage 不一致且未建立基线的启动阶段恢复，有限验证窗口 |
| Wi-Fi 同步 | 当前可见接口的 Profile 合并为 Global Union，并传播到所有可见接口 |
| Wi-Fi 删除 | 命名管道即时忘记 + 墓碑兜底；`--wifi-prune` / `--wifi-compact` 手工收敛 |
| 状态门控 | `bthserv` 处于 Pending 时等待；适配器未知/禁用时不恢复、不重启服务 |
| 安全 | Storage 递归 ACL（SYSTEM / Administrators）；日志脱敏，不记录 Link Key |
| 运维 | 服务失败自动重启（1/2/5 分钟）；单实例互斥；日志单份轮换 |

## 环境要求

| 项 | 要求 |
| --- | --- |
| 操作系统 | Windows 10 / 11（x64） |
| 编译器 | 64 位 MinGW-w64，`g++` 在 `PATH` 中 |
| 权限 | 安装/卸载/服务运行需要管理员；服务账户为 `LocalSystem` |
| 存储 | 一个非系统分区目录作为 `StoragePath`（冰点还原场景需为解冻分区） |

## 安装

<details>
<summary>展开构建与安装步骤</summary>

```bat
:: 1. 构建（输出 build\BLESync.exe 与 build\BLESync.ini）
build.bat

:: 2. 以管理员身份安装并启动服务
install.bat
:: 等价：build\BLESync.exe --install

:: 3. 卸载
uninstall.bat
:: 等价：build\BLESync.exe --uninstall
```

构建使用 MinGW `g++`，编译日志写入 `build\compile.log`。每次构建都会重新编译，避免误用旧 EXE。

服务信息：

```text
服务名：BLESync
显示名：BLESync Bluetooth Persistence Service
账户：LocalSystem
启动方式：SERVICE_AUTO_START（非延迟）
失败恢复：1 分钟、2 分钟、5 分钟后重启
```

</details>

## 快速开始

```bat
:: 查看蓝牙服务与适配器状态
build\BLESync.exe --status

:: 以前台模式运行服务工作线程（调试用）
build\BLESync.exe --console

:: 以当前权限捕获一次 Devices/Keys 快照
build\BLESync.exe --capture

:: 只处理 Wi-Fi 删除墓碑后退出
build\BLESync.exe --wifi-prune

:: 按 SSID 收敛 Wi-Fi Global
build\BLESync.exe --wifi-compact
```

`BLESync.exe` 无参数运行时会请求管理员权限、注册/更新服务并启动。

## 使用说明

### 蓝牙：镜像而不是覆盖

- 服务首次观察到本地状态时，把当前 `Devices` / `Keys` 作为基线发布到 Storage；
- 稳定运行期间检测到**本地增加或删除**，把本地状态发布到 Storage（支持增加与删除镜像）；
- 启动阶段若本地与 Storage 不一致且本进程尚未建立基线，才尝试恢复，并在恢复后重新读取验证；
- Storage 与本地都稳定但不一致时，**保留本地并记录冲突**，不静默覆盖用户刚做的配对/删除。

### Wi-Fi：Global Union + Propagation

- 当前可见 WLAN Interface 的 Profile 合并为 Global Union；
- 合并结果传播到所有当前可见 Interface；
- 常规删除走 IPC（`\\.\pipe\BLESync-WifiForget`），立即删除 Global 副本与 pending；
- 备选删除走墓碑文件，每轮扫描清理；
- 适配器拔出后 Windows WLAN API 不允许操作已移除的 Interface GUID，BLESync 保留 Global XML，等接口重新出现再传播；
- Wi-Fi 分支不调用 `netsh`，不重启 `WlanSvc`；只有显式墓碑才会调用 `WlanDeleteProfile`。

> [!WARNING]
> Wi-Fi Profile XML 可能包含本机保护的 `keyMaterial` 或企业认证信息。BLESync 不请求明文密钥、不把 XML/密钥写入日志；但 DPAPI、WPA3、802.1X/EAP 的跨 Windows 可用性必须实测，不能由 XML 文件存在推断。

### 蓝牙设备可见性边界

同步的是配对记录与认证材料，但 Windows 设置界面还依赖当前安装生成的 `Enum\BTH`、`Enum\BTHENUM`、`Control\DeviceClasses` 与 PnP 实例状态。本机实测出现过「BTHPORT 有两个设备目录，而 `Enum\BTHENUM` 没有对应实例，蓝牙 API 只能枚举到一个设备」的情况。因此：

- 复制 `Devices/Keys` **不能保证**设备出现在设置界面或可连接；
- BLESync 不复制 PnP/设备接口树、不伪造实例、不重启 `bthserv`；
- 服务只请求一次安全的 Bluetooth PnP 重新枚举并记录实际可见数量；
- 完整跨系统恢复仍需在目标 Windows 重新配对，或另行实现经验证的 PnP 重建方案。

## 工作原理

```mermaid
graph TD
    A[SCM 启动 BLESync] --> B[控制器/服务模式]
    B --> C[配置与 Storage ACL]
    B --> D[Bluetooth 分支]
    B --> E[Wi-Fi 分支 WifiSyncManager]
    D --> F[BTHPORT Devices/Keys 快照]
    F --> G[BLESNAP2 + SHA-256 + 原子替换]
    E --> H[WLAN Native API]
    H --> I[Global XML / pending / tombstones]
    E --> J[命名管道 BLESync-WifiForget]
    G --> K[StoragePath]
    I --> K
```

> 模块关系示意（experimental），以 `src/main.cpp`、`src/wifi.cpp` 为准。

**注册表递归模型**

快照树按 `Key { name, values[name] = {type, data}, children[name] }` 序列化，支持 `REG_SZ`、`REG_EXPAND_SZ`、`REG_BINARY`、`REG_DWORD`、`REG_QWORD`、`REG_MULTI_SZ` 等类型。写回时：

- 快照存在的 value 用 `RegSetValueExW` 写入；
- 快照不存在的 value 用 `RegDeleteValueW` 删除；
- 存在的子键递归处理，不存在的子键用 `RegDeleteTreeW` 删除。

该逻辑只允许用于批准的 BTHPORT 分支。

**快照与完整性**

- 文件头为 `BLESNAP2`，`FormatVersion=2`，后接递归键树；
- 写入：`.tmp` → `FlushFileBuffers` → 保留 `.backup` → `MoveFileExW` 原子替换；
- 载荷用 Windows CNG `BCrypt*` 计算 SHA-256，`state\metadata.ini` 记录 `Hash` / `Bytes` / `UpdatedTick`；
- 读取时重新计算摘要，格式损坏或无法计算则拒绝使用。

**状态门控**

- `bthserv` 为 `START_PENDING` / `STOP_PENDING` 时等待；
- 适配器未知、禁用或 Radio 状态无法确认时：不恢复、不启动蓝牙、不重启 `bthserv`；
- 每 250ms 检查适配器 PnP 状态边沿，`disabled → enabled` 时立即触发一次同步，不等完整扫描周期；
- 并发写 Storage 使用 `Global\BLESync.StorageLock`，最多等 2 秒，超时安全退出本轮。

## API 参考

对外接口是 **CLI 子命令**、**命名管道 IPC** 与**文件布局协议**。完整参数、消息格式与退出语义见 [`docs/API.md`](./docs/API.md)。

| 接口 | 类型 | 说明 |
| --- | --- | --- |
| `--install` / `--uninstall` | CLI | 安装/卸载服务，需要管理员 |
| `--status` | CLI | 输出 Bluetooth 服务与适配器状态 |
| `--capture` | CLI | 当前权限捕获一次快照 |
| `--console` | CLI | 前台运行服务工作线程 |
| `--wifi-prune` | CLI | 只处理墓碑后退出 |
| `--wifi-compact` | CLI | 按 SSID 收敛 Global 后退出 |
| `\\.\pipe\BLESync-WifiForget` | IPC | `forget\t<SSID UTF-8>`，回执 `OK global=<n>` / `ERR` |

## 配置

`BLESync.ini` 必须与 EXE 同目录，程序不依赖当前工作目录。

```ini
[BLESync]
StoragePath=D:\BLESyncData
ScanInterval=5
LogLevel=INFO
LogSensitiveNames=false

[Bluetooth]
Enabled=true
SyncOnServiceStart=true
SyncOnBluetoothEnable=true

[WiFi]
Enabled=true
ScanInterval=5
SyncOnServiceStart=true
SyncOnWiFiEnable=true
```

| 键 | 默认 | 说明 |
| --- | --- | --- |
| `[BLESync] StoragePath` | `BLESyncData`（EXE 目录） | 快照、Wi-Fi 数据与日志根目录 |
| `[BLESync] ScanInterval` | `5` | 扫描间隔秒，最小 1 |
| `[BLESync] LogLevel` | `INFO` | 日志级别 |
| `[BLESync] LogSensitiveNames` | `false` | 是否记录 Wi-Fi SSID/Profile 名 |
| `[Bluetooth] Enabled` | `true` | 蓝牙模块总开关 |
| `[Bluetooth] SyncOnServiceStart` | `true` | 服务启动时同步蓝牙 |
| `[Bluetooth] SyncOnBluetoothEnable` | `true` | 适配器启用边沿时同步 |
| `[WiFi] Enabled` | `true` | Wi-Fi 同步总开关 |
| `[WiFi] ScanInterval` | `5` | Wi-Fi fallback 扫描秒 |
| `[WiFi] SyncOnServiceStart` | `true` | 启动时执行 Wi-Fi 扫描/传播 |
| `[WiFi] SyncOnWiFiEnable` | `true` | Wi-Fi 通知后同步 |

存储布局：

```text
<StoragePath>/
├─ registry/
│  ├─ devices.regdata
│  ├─ devices.regdata.backup
│  ├─ keys.regdata
│  └─ keys.regdata.backup
├─ state/
│  └─ metadata.ini
├─ wifi/
│  ├─ profiles/<sha256>.xml
│  ├─ pending/
│  └─ tombstones/<sha256>.tombstone
└─ logs/
   ├─ BLESync.log
   └─ BLESync.log.previous
```

Storage ACL 递归应用：`SYSTEM` 与 `BUILTIN\Administrators` 完全控制；普通用户不可读取。

## 项目结构

```text
BLESync/
├── src/
│   ├── main.cpp        # 服务、注册表、快照、控制器、IPC
│   ├── security.cpp    # Storage ACL 与安全辅助
│   └── wifi.cpp/.h     # WifiSyncManager 与 WLAN Native API
├── tests/
│   ├── run_static_tests.ps1
│   └── TEST_PLAN.md
├── docs/
│   ├── BluetoothRegistryAnalysis.md
│   ├── WifiProfileAnalysis.md
│   └── WifiSyncDesign.md
├── BLESync.ini
├── build.bat
├── install.bat
└── uninstall.bat
```

## 常见问题

**Q：服务启动后没有同步？**
查看 `<StoragePath>\logs\BLESync.log`，并用 `sc.exe queryex BLESync` 检查状态。`bthserv` 处于 Pending 或适配器禁用时服务会等待。

**Q：`--capture` 读取 `Keys` 失败？**
管理员上下文也可能被拒绝；真正的敏感分支需要服务以 `LocalSystem` 运行。不要通过放宽注册表权限来绕过。

**Q：复制了 `Devices/Keys`，设备却没出现在设置里？**
这是已知边界：Windows 还依赖 `Enum\BTHENUM` 等 PnP 数据。请在目标系统重新配对，或参考 `docs/BluetoothRegistryAnalysis.md` 做差分实验。

**Q：删除 Wi-Fi 后又被同步回来？**
常规删除应走 IPC；若 IPC 不可用，墓碑有 10 分钟兜底有效窗口。可用 `--wifi-prune` 手工收敛。

**Q：Storage 冲突会覆盖我本地的配对吗？**
不会。当前策略保留稳定本地状态并记录冲突。

**Q：快照损坏怎么办？**
服务会保留当前注册表并拒绝导入未知快照；不要手工导入来源不明的 Registry 文件。

## 贡献

1. 修改注册表写回逻辑必须限定在批准的 BTHPORT 分支；
2. 新增日志字段时保持脱敏：不输出 Link Key、Wi-Fi 密钥或连续长十六进制密文；
3. 提交前运行：

   ```powershell
   powershell -ExecutionPolicy Bypass -File tests\run_static_tests.ps1
   build.bat
   ```

4. 动态验证需要管理员权限与可控的双系统实验环境，未验证项不要写成已通过。

## 许可证

本仓库**未提供 LICENSE 文件**。在补充许可证前，默认保留所有权利。
