# BLE 升级闭环说明（无需路由器）

> 建立日期：2026-12-26
> 目标：不依赖WiFi路由器，用电脑通过 BLE 完成「触发进升级模式 → 推送固件 → 重启验证 → 读遥测/调参」全闭环，并可与我方 AI 自动调试流程衔接。

**实测结果**　2026-12-26 维护版连续两轮升级成功，第三轮更换镜像并模拟丢包后补发成功。运行槽依次为 `ota_1 → ota_0 → ota_1`。详见 [实测记录](04-固件编译与烧录记录.md#73-反复升级验证)。

## 1. 服务与通道设计

在兼容原厂 NUS 服务 `6E400001-B5A3-F393-E0A9-E50E24DCCA9E` 的基础上扩展三特征，设备名保留 `ZHX_TEC`（原厂 App 仍能识别）：

| 特征 | UUID 后缀 | 属性 | 用途 |
|---|---|---|---|
| RX | `6E400002-...` | WRITE / WRITE_NR | JSON 命令，`\n` 结尾，支持分片重组 |
| TX | `6E400003-...` | NOTIFY + CCCD | JSON 响应 / 遥测，按协商 MTU-3 自动分片 |
| FW | `6E400004-...` | WRITE_NR | 4 字节小端文件偏移 + 固件数据，仅 BOOT 有效 |

- BOOT 与 APP 都运行同一套 `ble_ota.{h,cpp}` + `ble_proto.{h,c}`；代码放在 `ble/` 并同步到 `boot/`、`app/`，三处必须保持一致。
- 协议层 `ble_proto.c` 为纯 C99，不依赖 Arduino，可由本机 GCC 直接编译校验（`ble/Makefile`）。
- 固件完整性由 IEEE CRC32（与 Python `zlib.crc32` 一致）在 `fw_end` 时校验，长度不足时拒绝提交，CRC 不符时中止。脚本遇错尝试发送 `fw_abort`，断开连接也会清理会话。
- 鉴权：BLE 连接后默认未鉴权，仅允许 `ping` / `status` / `auth`；`{"cmd":"auth","pass":"<otaPassword>"}` 通过后才能写参数或刷固件。密码与 HTTP 共用 NVS `ota_net` 中的 `otaPassword`（默认 `12345678`）。

## 2. BLE OTA 协议 v2

1. 电脑先检查 APP 的 ESP32-S3 镜像头、大小、协议标识和附带的 SHA-256。只传单个 APP 镜像。合并镜像、BOOT 和旧 APP 会在重启前被脚本拦下。
2. 按名称和地址连接，执行 `ping`、`auth`、`status`。若当前是 APP，发送 `ota_enter`，APP 停车并在 NVS 的 `ota_net/last_app` 记录当前运行槽位，再设置 `factory` 启动。设置 factory 后不能单靠 otadata 判断原槽位。
3. 重连相同 BLE 地址，检查 BOOT 的 `proto=2`、`running=factory`、目标分区和起始地址。没有迁移记录时按 `ota_0`、`ota_1` 顺序查找已有 APP 描述并保护该槽。两槽都为空时先写 `ota_0`。此后两个 2176 KiB 槽位轮换，起始地址分别为 `0x210000` 和 `0x430000`。
4. 发送 `{"cmd":"fw_begin","proto":2,"size":N,"crc":C}`。BOOT 使用 `OTA_WITH_SEQUENTIAL_WRITES` 按需擦除，直接返回 `fw_ready`，其中包含大小、CRC、协商 MTU 和窗口上限。
5. 每个窗口最多 12 帧，每帧载荷为 `min(MTU-3, 500)-4` 字节，前置一个 uint32 小端文件偏移。FW 使用 WRITE_NR，RX 使用带应答的 WRITE。两者在设备侧按接收顺序入队，由 BOOT 主循环处理。每窗口发一次 `{"cmd":"fw_sync"}`，校验设备已写入的连续字节数 `written` 和累计 `crc`。出现缺口时只从已确认处重发，并缩小窗口。重复帧和跳号帧不会写入。
6. 最后一段也必须确认。发送 `{"cmd":"fw_end","reboot":true}`，BOOT 完成长度、CRC 和 ESP-IDF 镜像校验，再切换分区并重启。
7. 重连原设备，必须读到 `role=app`、`ota_proto=2`、`running` 与 `next_boot` 同为目标槽，且 `sha256` 等于本地镜像末尾的 32 字节摘要。摘要覆盖除末尾摘要外的镜像内容，与整个 .bin 文件的哈希不同。脚本只在全部轮次通过后返回 0。

主要命令：

| 命令 | 适用 | 说明 |
|---|---|---|
| `ping` / `auth` / `status` | 两者 | 状态与鉴权 |
| `telemetry` / `config` / `config_set` | APP | 与 `/api/*` 共用同一套业务处理 |
| `ota_enter` | APP | 安全停车并重启进 BOOT |
| `net_set` | 两者 | 写共享 NVS 配网（SSID/密码/静态 IP/OTA 密码） |
| `fw_begin` / `fw_sync` / `fw_end` / `fw_abort` | BOOT | 固件会话 |
| `bootapp` / `rollback` / `reboot` | BOOT | 分区切换 |

## 3. 编译

### 3.1 本机 GCC 编译协议层（已验证）

```bash
cd D:/gitwork/FootWheelRobot/codework/ble
"D:/toolchain/xpack-windows-build-tools-4.4.1-3/bin/make.exe" check
```

本机 `D:/toolchain/xpack-arm-none-eabi-gcc-15.2.1-1.1/bin/arm-none-eabi-gcc.exe` 是 **ARM Cortex-M 交叉编译器**（GCC 15.2.1），可用来编译、静态检查 `ble_proto.c` 与自测程序，生成 `libbleproto.a` / `ble_proto_test.elf`；但它**不能生成 ESP32-S3 可执行的机器码**（ESP32-S3 是 Xtensa LX7 架构）。

### 3.2 编译 ESP32-S3 固件（需要 Xtensa GCC）

使用 Arduino IDE 2.3.4 + ESP32 开发板 3.1.3（参数见 `01-局域网OTA升级工程说明.md`）：
- 分区表选自定义 `partitions.csv`；
- 分别打开 `boot/boot.ino` 与 `app/app.ino` 编译，把 `boot/boot.ino` 编译出的固件烧到 `factory`。

也可使用 Espressif 官方 Xtensa GCC（`xtensa-esp-elf`，基于 GCC 14.2.0）配合 arduino-cli / ESP-IDF 工具链编译。

## 4. 怎样刷到车上

### 4.1 首次：USB-C 烧录 BOOT（只需一次）

1. 用带数据的 Type-C 线连接主控板**丝印 `UART` 的口**，Arduino IDE 选 `USB-SERIAL CH340/CH343 (COMx)`（自动进下载模式最稳）；若要查看 115200 日志，烧完换插丝印 `USB` 的口，端口名为 `ESP32 Family Device (COMx)`。两个口的区别见 `04-固件编译与烧录记录.md` 5.1 节。
2. 工具 → 分区方案 → 选 `Robot OTA (Boot 2MB + 2x2.1MB APP)`（即根目录 `partitions.csv`，安装方法见 `01-局域网OTA升级工程说明.md` 3.2 节）。
3. 打开 `boot/boot.ino`，用 DIO 80 MHz 编译上传（`USB CDC On Boot: Enabled`、`Flash Size: 8MB`、`PSRAM: Disabled`）。
4. 上传完成后应看到 `[BLE] GATT ready: ZHX_TEC | role=boot`。未配网时默认只开 BLE，需要网页配网时在 BOOT 运行后短按 BOOT 键启用热点。
5. **此时机器人不会自平衡**（BOOT 内电机完全不输出），请把车放平。

### 4.2 日常编译与无线升级

本机从 PowerShell 进入 `D:/gitwork/FootWheelRobot/codework`，使用 `py` 启动已装 bleak 的 Python。本机的 `python` 可能指向 Windows 应用执行别名。首次安装依赖可执行 `py -m pip install bleak`。

```powershell
py tools/ble_loop.py scan
py tools/ble_loop.py --address 10:BD:A3:5E:29:CD probe
py tools/build_ota.py app_maintenance
py tools/ble_loop.py --address 10:BD:A3:5E:29:CD flash --firmware firmware/app_maintenance.bin --repeat 2
```

维护版使用 `-DROBOT_OTA_MAINTENANCE`，不启动 WiFi 和 HTTP，跳过电机、舵机和传感器初始化，状态为 `maintenance=true`、`robot_ready=false`。用于验证升级，不做调参。正式版在 IMU 或任一 AS5600 缺失时也保留 BLE 服务并禁用驱动。升级校验通过只表示 APP 上线且镜像正确。做平衡测试前必须另查 `robot_ready=true`。

**正式版可能在上电后立即驱动轮子和舵机。** 先固定车身、让车轮悬空并留足腿部活动空间，确认可以测试运动后再运行正式版升级命令。

```powershell
py tools/build_ota.py app
py tools/ble_loop.py --address 10:BD:A3:5E:29:CD flash --firmware firmware/app.bin
```

`--repeat` 默认 1，`--wait` 默认每次重连等 45 秒。`--pass` 和 `--address` 放在子命令前。更换机器人需替换地址。离线测试命令为 `py -m unittest discover -s tools -v`。

`py tools/build_ota.py boot` 只生成 BOOT 镜像。旧版 BOOT 需要先通过 UART 更新到 v2，本板若曾用 QIO 构建，必须同步更新 `0x0 firmware/bootloader.bin` 和 `0x10000 firmware/boot.bin`，详见 04 第 7 节。切勿在 APP 运行时直接把 BOOT 镜像发到 FW 特征。

### 4.3 救急与回退

- APP 主循环仍在运行时可长按板载 BOOT 键（GPIO0）3 秒进 BOOT。若启动阶段卡死、主循环没有运行，按键逻辑也不会执行，需用 UART 恢复。
- 刷入的 APP 起不来：BLE 连 BOOT 后发 `{"cmd":"rollback"}` 或 `{"cmd":"bootapp"}`；
- 完全无法进系统：USB-C 重烧 `boot/boot.ino` 到 factory（分区表已存在时不必重烧分区表）。

## 5. 安全事项

1. **进 BOOT 瞬间电机会立即停止输出**，机器人会倒下；升级前务必平放或支起。
2. 首次配网后应通过 `net_set` 或 BOOT 网页修改默认 OTA 密码 `12345678`。
3. BLE 是近场通道，但仍设了密码鉴权；不要把默认密码带到公开场合。
4. WiFi 与 BLE 共用 2.4GHz 射频，WiFi 大文件传输时 BLE 可能变慢；BLE 升级时建议关闭或忽略 WiFi 负载，两者不要同时满载。
5. 固件的实时平衡循环仍在 Core 1，BLE 回调与 TX 分片在 Core 0，不阻塞平衡控制。

## 6. 失败处理

- 中途断开或 30 秒无活动，BOOT 中止会话并保留原 APP 槽。重新执行 flash 会从头写入。窗口内的缺包补发只适用于当前连接。
- 若最后提交附近断线，先用 probe 检查运行分区和镜像摘要。脚本不会把失联当成成功，也不会在结果未知时自动重复提交。
- APP 的 BLE 通信由 Core 0 的 WebTask 处理。停机和进入 factory 由 Core 1 的主循环执行，启动阶段可能需要等待外设初始化返回。
- 旧版的整槽擦除、8 ms 节流和 `fw_progress` 已由 v2 替换。历史记录保留在 [烧录笔记](04-固件编译与烧录记录.md) 第 6 节。
