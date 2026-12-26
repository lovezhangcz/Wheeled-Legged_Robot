# 桌面双轮足机器人 · 局域网 OTA 升级工程说明

> 建立日期：2026-12-26
> 目标：电脑与机器人在**同一局域网**下，用脚本或浏览器上传 APP 镜像。机器人连接 2.4 GHz，电脑可以使用同一局域网的 5 GHz 或有线连接。
> 工程位置：`codework/boot/`（常驻引导升级器）、`codework/app/`（机器人应用固件）、`codework/partitions.csv`（共用分区表）。

## 1. 架构与分区布局

ESP32-S3 的二级 bootloader 根据 `otadata` 决定启动哪个 app 分区。本方案把 `factory` 固定为常驻 BOOT（永不被 OTA 覆盖），`ota_0 / ota_1` 作为 APP 双槽轮换：

| 分区 | 类型 | 偏移 | 大小 | 用途 |
|---|---|---|---|---|
| `nvs` | data/nvs | `0x9000` | 20KB | Preferences：共享 WiFi/OTA 配置、PID 参数、回滚槽位 |
| `otadata` | data/ota | `0xE000` | 8KB | 记录当前启动的 app 分区 |
| `factory` | app/factory | `0x10000` | 2MB | **BOOT 工程**（Web 配网 + 固件上传 + 槽位切换 + 回滚，实测 1,619,248 B） |
| `ota_0` | app/ota_0 | `0x210000` | 2176KB | APP 槽位 A（实测 1,758,896 B） |
| `ota_1` | app/ota_1 | `0x430000` | 2176KB | APP 槽位 B |
| `spiffs` | data/spiffs | `0x650000` | 1600KB | 预留（音频资源/日志） |
| `coredump` | data/coredump | `0x7E0000` | 128KB | 崩溃转储 |

> 注：ESP32-S3 的 PHY 校准数据存于 eFuse/NVS，无需独立 `phy_init` 分区；原 1MB factory + phy_init 布局会导致分区重叠，已按 Arduino 官方 `default_8MB.csv` 规范修正。

启动与升级链路：

```
上电 → ROM → 二级bootloader → otadata 指向的分区
                                ├─ factory (BOOT)：连路由器，网页上传 app.bin → 写入另一 ota 槽 → 切换 otadata → 重启
                                └─ ota_0 / ota_1 (APP)：正常平衡运行，/ota/enter 或 BOOT 键长按3秒 → 安全停车 → 指向 factory → 重启
```

**为什么这样设计**：升级时运行的是 BOOT，电机驱动完全不输出；且 BOOT 在 factory 分区不会被升级覆盖，即使新 APP 有问题也能随时回到 BOOT 重刷或回滚。

## 2. 工程文件

| 路径 | 说明 |
|---|---|
| `boot/boot.ino` | BOOT 主程序：状态页、配网页、固件上传、A/B 写入、启动切换、回滚、/status |
| `boot/ota_common.h/.cpp` | 与 APP 共用的 NVS 配置、WiFi 连接、鉴权、分区操作 |
| `boot/partitions.csv` | 分区表副本 |
| `boot/platformio.ini` | PlatformIO 构建配置 |
| `app/app.ino` | 原厂主程序 + `otaAppPoll()` 安全停车与重启入口 |
| `app/WebConfig.h/.cpp` | 原厂网页调参，改为优先连共享局域网（失败回退原厂 AP `ZHX_Robot`）并暴露 `getServer()` |
| `app/ota_app.h/.cpp` | `/ota/enter`、`/ota/status`、BOOT 键长按 3 秒进升级模式 |
| `app/ota_common.h/.cpp` | 与 BOOT 完全一致的一份副本 |
| `app/` 其余 12 个文件 | 原厂未修改的显示/手柄/语音/舵机/蓝牙代码 |
| `app/partitions.csv`、`app/platformio.ini` | 分区表与构建配置 |

> `boot/` 与 `app/` 的 `ota_common.{h,cpp}` 及 `partitions.csv` 必须保持同步，修改一处请同步另一处。

## 3. 编译与首次烧录（只需做一次）

### 3.1 公共参数

 Arduino IDE 2.3.4 + ESP32 开发板包 3.1.3，与原厂编译说明保持一致：

- 开发板：`ESP32S3 Dev Module`
- `USB CDC On Boot`: `Enabled`
- `Flash Size`: `8MB`
- `Flash Mode` 必须选 `DIO 80MHz`。本机 QIO 会导致运行时读取 Flash 错误，详见 04 第 7 节。
- `Partition Scheme`: 选下面安装的自定义方案 `Robot OTA (Boot 2MB + 2x2.1MB APP)`
- `PSRAM`: `Disabled`
- 端口：主控板有两个 Type-C 口，烧录优先选丝印 `UART` 对应的 `USB-SERIAL CH340/CH343 (COMx)`（自动进下载模式最稳）；看 115200 串口日志则换插丝印 `USB` 对应的 `ESP32 Family Device (COMx)`。详表见 `04-固件编译与烧录记录.md` 5.1 节
- 依赖库（仅 APP 需要）：`Simple_FOC`（原厂修改版）、`MPU6050`、`MPU6050_tockn`、`ESP32Servo`，即 `code_ref/库文件/` 下 4 个 zip；BOOT 只用 ESP32 内置库，无外部依赖。

### 3.2 安装自定义分区表（Arduino IDE）

1. 找到 ESP32 包安装目录，Windows 通常为：
   `%LOCALAPPDATA%\Arduino15\packages\esp32\hardware\esp32\3.1.3\`
2. 把 `codework/partitions.csv` 复制为 `tools/partitions/robot_ota_8MB.csv`；
3. 在同目录新建或追加 `platform.local.txt`（若已有则追加两行，不改 `boards.txt`）：

   ```ini
   esp32s3.menu.PartitionScheme.robot_ota=Robot OTA (Boot 2MB + 2x2.1MB APP)
   esp32s3.menu.PartitionScheme.robot_ota.build.partitions=robot_ota_8MB.csv
   ```

4. 重启 Arduino IDE，在 `工具 → Partition Scheme` 中即可看到新选项。

### 3.3 备选：PlatformIO 一键编译

两个工程均带 `platformio.ini`，已指定 `board_build.partitions = partitions.csv`：

```bash
cd codework/boot && pio run -e esp32s3 --target upload     # 首次 USB 烧 BOOT
cd codework/app  && pio run -e esp32s3                      # 生成 .pio/build/esp32s3/firmware.bin
```

APP 工程用 PlatformIO 时，先把 `code_ref/库文件/` 的 4 个 zip 解压到 `app/lib/`（每个 zip 解压为一层库目录）。

### 3.4 首次烧录顺序

1. 机器人**断电或平放**，数据 Type-C 线接主控板丝印 `UART` 的口（不是 `USB` 口，也不是底板「语音下载接口」4Pin 排针）；
2. 选好自定义分区表，打开 `boot/boot.ino`，编译并上传（烧到 `factory / 0x10000`）；
3. 未配网时 BOOT 默认开启 BLE。稳定供电后，在 `codework` 目录运行 `py tools/wifi_setup.py`，通过蓝牙输入 2.4 GHz Wi-Fi 名称和密码。连接成功后，机器人保存网络并显示 DHCP 地址。以后的 BOOT 自动回连。多台同名设备需加 `--address`。
4. 如需网页配网，在未连上路由器的 BOOT 中短按板载 BOOT 键，电脑连接 `ZHX_Robot_Boot` 热点（初始密码 `12345678`），打开 `http://192.168.4.1/`。默认登录为 `admin / 12345678`。网页可修改 OTA 账号或使用同网段静态 IP，密码框留空保留原值。

## 4. 日常升级流程

脚本升级详见 [BLE 配网与升级闭环说明](03-BLE升级闭环说明.md) 第 4.3 节。以下是正式 APP 的浏览器操作。

1. 电脑编译 `app/` 得到 `firmware.bin`（PlatformIO 在 `app/.pio/build/esp32s3/firmware.bin`；Arduino IDE 用「项目 → 导出已编译的二进制文件」）。
2. 将机器人**平放、支起或断电**，避免失稳。
3. 任选一种方式进入 BOOT：
   - 浏览器访问 `http://<机器人IP>/ota/enter`（需输入 OTA 账号密码）；
   - 或按住板载 **BOOT 键（GPIO0）3 秒**；
   - 或直接在 BOOT 页面点「重启 BOOT」。
4. 刷新 `http://<机器人IP>/`（或 `http://wheelrobot.local/`），在「上传 APP 固件」选择 `.bin` 并点击上传；
5. BOOT 自动把固件写入另一 OTA 槽位、校验、切换启动分区，3 秒后重启进入新 APP；
6. 验证新 APP：`http://<机器人IP>/ota/status` 返回 JSON，含 `running`、`next_boot`、`build` 时间。

**回滚**：若新 APP 异常，重新进 BOOT（BOOT 键长按 3 秒最可靠），点击「回滚到上一可用槽位」，或再次上传上一个已知正常的 `.bin`。

## 5. 安全与排错

- **务必改掉默认 OTA 密码 `12345678`**；共同局域网内任何设备都能访问 `80` 端口，当前仅做 HTTP Basic Auth，不提供公网暴露能力。若需外网升级，请另加 VPN（Tailscale/ZeroTier），不要直接端口映射。
- **静态 IP 冲突**：若 `192.168.1.200` 被占用，在配网页改成路由器 DHCP 范围外的空闲地址；勾选「使用静态 IP」可保证 BOOT 与 APP 地址一致，避免刷新后找不到设备。Windows 解析 `wheelrobot.local` 需要 Bonjour 服务，直接用 IP 最稳。
- **2.4GHz 限制**：ESP32-S3 不支持 5GHz；若路由器开启「AP 隔离/访客网络」，同网段设备将无法互访，需关闭。
- **升级失败变砖**：BOOT 在 factory 分区不受影响，长按 BOOT 键 3 秒或重新 USB 烧录 BOOT 即可恢复。
- **分区表不匹配**：`boot` 和 `app` 必须使用同一份 `partitions.csv`；若误用原厂单 app 分区表烧录，`esp_ota_*` 会报分区找不到。
- **进入升级瞬间会失稳**：BOOT 运行期间电机不输出，机器人会倒下；请勿在站立/移动状态触发升级。
- **调参数据保留**：原厂 PID 参数存在 NVS 的 `robot_config` 命名空间，OTA 升级不会擦除 NVS，升级后参数自动沿用。

## 6. 后续可扩展

- APP 侧加入心跳看门狗、状态遥测、远程遥操作（见 `00-项目现状与改造方案.md`）；
- BOOT 侧可增加固件版本校验/签名、自动向电脑上报版本、或从局域网 HTTP 服务器拉取固件（当前为电脑主动推送）；
- 新增 INMP441 + MAX98357A 后，音频任务放 Core 0，OTA 上传也由 Core 0 的 Web 服务处理，升级时不要同时推流音频。
- **程序化自动闭环**：boot 另提供 `/api/flash` 裸二进制上传，app 另提供 `/api/telemetry`、`/api/config` 等 JSON 接口，配合 `tools/robot_loop.py` 可由 AI 全自动完成升级与调参闭环，详见 `note/02-局域网自动化闭环调试.md`。
