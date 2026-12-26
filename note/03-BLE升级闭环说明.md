# BLE 升级闭环说明（无需路由器）

> 建立日期：2026-12-26
> 目标：不依赖WiFi路由器，用电脑通过 BLE 完成「触发进升级模式 → 推送固件 → 重启验证 → 读遥测/调参」全闭环，并可与我方 AI 自动调试流程衔接。

## 1. 服务与通道设计

在兼容原厂 NUS 服务 `6E400001-B5A3-F393-E0A9-E50E24DCCA9E` 的基础上扩展三特征，设备名保留 `ZHX_TEC`（原厂 App 仍能识别）：

| 特征 | UUID 后缀 | 属性 | 用途 |
|---|---|---|---|
| RX | `6E400002-...` | WRITE / WRITE_NR | JSON 命令，`\n` 结尾，支持分片重组 |
| TX | `6E400003-...` | NOTIFY + CCCD | JSON 响应 / 遥测，按协商 MTU-3 自动分片 |
| FW | `6E400004-...` | WRITE_NR | 裸二进制固件分片，仅 BOOT 有效 |

- BOOT 与 APP 都运行同一套 `ble_ota.{h,cpp}` + `ble_proto.{h,c}`；代码放在 `ble/` 并同步到 `boot/`、`app/`，三处必须保持一致。
- 协议层 `ble_proto.c` 为纯 C99，不依赖 Arduino，可由本机 GCC 直接编译校验（`ble/Makefile`）。
- 固件完整性由 IEEE CRC32（与 Python `zlib.crc32` 一致）在 `fw_end` 时校验，长度或 CRC 不符即 `esp_ota_abort` 并回滚会话。
- 鉴权：BLE 连接后默认未鉴权，仅允许 `ping` / `status` / `auth`；`{"cmd":"auth","pass":"<otaPassword>"}` 通过后才能写参数或刷固件。密码与 HTTP 共用 NVS `ota_net` 中的 `otaPassword`（默认 `12345678`）。

## 2. 完整闭环流程

```
电脑 (ble_loop.py)
  │ 1. 连 ZHX_TEC，auth，ping 确认 role=app
  │ 2. {"cmd":"ota_enter"}  → APP 安全停车 + 设置启动分区 factory + 重启
  │ 3. 等待重新广播，连接 BOOT，auth，ping 确认 role=boot
  │ 4. {"cmd":"fw_begin","size":N,"crc":C}
  │ 5. 固件按 MTU-3 分包写 FW 特征（每 32 包回报 fw_progress）
  │ 6. {"cmd":"fw_end","reboot":true} → esp_ota_end + 切换 ota_0/ota_1 + 重启
  └ 7. 重连 APP，status 校验 running 分区，telemetry / config_set 调参
```

主要命令：

| 命令 | 适用 | 说明 |
|---|---|---|
| `ping` / `auth` / `status` | 两者 | 状态与鉴权 |
| `telemetry` / `config` / `config_set` | APP | 与 `/api/*` 共用同一套业务处理 |
| `ota_enter` | APP | 安全停车并重启进 BOOT |
| `net_set` | 两者 | 写共享 NVS 配网（SSID/密码/静态 IP/OTA 密码） |
| `fw_begin` / `fw_end` / `fw_abort` | BOOT | 固件会话 |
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
3. 打开 `boot/boot.ino`，按原厂参数编译上传（`USB CDC On Boot: Enabled`、`Flash Size: 8MB`、`PSRAM: Disabled`）。
4. 上传完成后打开串口监视器，应看到 `[BLE] GATT ready: ZHX_TEC | role=boot` 与 `[OTA] Auth user: admin | pass: 12345678`。
5. **此时机器人不会自平衡**（BOOT 内电机完全不输出），请把车放平。

### 4.2 之后：全 BLE 无线升级与调试

电脑安装依赖：`pip install bleak`

```bash
cd D:/gitwork/FootWheelRobot/codework
python tools/ble_loop.py scan                                   # 应看到 ZHX_TEC
python tools/ble_loop.py probe                                  # 连上并读状态
python tools/ble_loop.py flash --firmware <编译出的app.bin>      # 自动进 BOOT -> 刷入 -> 重启 -> 校验
python tools/ble_loop.py telemetry --seconds 3                  # 读倾角遥测
python tools/ble_loop.py config --set angle_zero_low=0.5        # 在线调参
python tools/ble_loop.py tune --rounds 1 --armed --persist      # BLE 自动试调零点
```

BLE 传输速度与 MTU 直接相关：Windows 默认协商 MTU 通常 185~517，有效分包 182~514 字节；若 MTU 仅 23（20 字节/包），2MB 固件会很慢，建议先在 Windows 蓝牙设置或脚本中确认 `mtu_size`。升级期间保持机器人与电脑在 1 米内，勿遮挡 ESP32 板载天线。

### 4.3 救急与回退

- APP 无法连接时：长按板载 BOOT 键（GPIO0）3 秒强制进 BOOT；
- 刷入的 APP 起不来：BLE 连 BOOT 后发 `{"cmd":"rollback"}` 或 `{"cmd":"bootapp"}`；
- 完全无法进系统：USB-C 重烧 `boot/boot.ino` 到 factory（分区表已存在时不必重烧分区表）。

## 5. 安全事项

1. **进 BOOT 瞬间电机会立即停止输出**，机器人会倒下；升级前务必平放或支起。
2. 首次配网后应通过 `net_set` 或 BOOT 网页修改默认 OTA 密码 `12345678`。
3. BLE 是近场通道，但仍设了密码鉴权；不要把默认密码带到公开场合。
4. WiFi 与 BLE 共用 2.4GHz 射频，WiFi 大文件传输时 BLE 可能变慢；BLE 升级时建议关闭或忽略 WiFi 负载，两者不要同时满载。
5. 固件的实时平衡循环仍在 Core 1，BLE 回调与 TX 分片在 Core 0，不阻塞平衡控制。

## 6. 实机验证结论与已知限制（2026-12-26）

已在上机环境验证：`scan` / `probe` / `auth` / `status` 正常，MTU 实际协商 517（500 字节/包），`fw_begin` → OTA 分区擦除 → `fw_ready` → FW 分片发送链路可跑通。为落地这条链路做的修复：

- 设备端 JSON 键值定位错误与 32 位 CRC 精度问题（三份 `ble_ota.cpp` 同步修复）；
- `esp_ota_begin()` 擦除 2.125MB 分区改为独立 FreeRTOS 任务 + `fw_ready` 握手，避免在 BLE 回调或 `loop()` 中同步擦除阻塞通知；
- `tools/ble_loop.py` 增加 `fw_ready` 等待、异常栈、8ms 发送节流与设备错误通知检测。

**尚未端到端成功的部分**：WRITE_NR 无流控，实测未节流时设备端只写入前约 42.5KB 即中止（读回 ota_0 与 `app.bin` 比对确认）；活跃 BLE 连接下擦除偶发 120 秒超时。因此**固件升级目前推荐走 HTTP `/api/flash` 或 USB**，BLE 通道先作为近场控制/遥测/参数闭环使用。后续要做的是按 `fw_progress` 做滑动窗口确认（或每 N 包 ACK）并在擦除阶段降低 BLE 流量。

完整实机记录、原厂备份位置与 otadata 恢复方法见 `note/04-固件编译与烧录记录.md` 第 6 节。
