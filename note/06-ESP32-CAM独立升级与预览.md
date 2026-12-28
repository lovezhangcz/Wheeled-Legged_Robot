# ESP32-CAM 独立升级与预览

主板、摄像头同时在线时，使用 `--board` 选择设备。主板沿用原有默认值。两块板各自存储 Wi-Fi 配置，摄像头升级不需要主板参与。

| 项目 | 主板 | 摄像头 |
| --- | --- | --- |
| 上位机参数 | `--board robot` 或省略 | `--board camera` |
| BLE 广播名 | `ZHX_TEC` | `ZHX_CAM` |
| HTTP 服务 | `wheelrobot.local:80` | `wheelcam.local:8081` |
| BOOT / APP 构建目标 | `boot` / `app` | `camera_boot` / `camera_app` |
| OTA 镜像 | `firmware/app.bin` | `firmware/camera/app.bin` |
| Flash | ESP32-S3 8 MB | ESP32 4 MB |
| APP 槽起点 | 0x210000 / 0x430000 | 0x160000 / 0x2b0000 |

BLE 复用 NUS 服务和升级协议 v2，通过名称、地址及板型区分设备，没有 TCP 端口。多台同名设备需加 `--address`。工具在进 BOOT 前校验芯片、文件大小、APP 标识、摘要和设备板型。早期没有板型字段的固件仅按主板处理。BOOT 检查 APP 标识并由 ESP-IDF 校验镜像。重启后按目标槽及 SHA-256 验收。摘要和标记用于防误刷，不提供固件签名认证。

## 结构与编译

共用 `boot/boot.ino`、`boot/boot_flash.cpp`、`boot/ota_common.*` 与 `ble/`。摄像头应用在 `camera/camera.ino`，不链接电机、舵机和姿态控制库。`tools/build_ota.py` 在 `build/camera_src/` 组装独立 Arduino sketch，编译时定义 `OTA_CAMERA`，分区表来自 `camera/partitions.csv`。不要直接使用 Arduino IDE 的默认分区表或烧录自动生成的 merged.bin。

环境沿用 [编译记录](04-固件编译与烧录记录.md)。摄像头需要 Arduino-ESP32 3.1.3 的经典 ESP32 SDK、NimBLE-Arduino 2.5.2 和 Python bleak。主板仍用内置 BLE 库。在仓库根目录执行以下命令。

```powershell
D:/toolchain/arduino-cli/arduino-cli.exe --config-file D:/toolchain/arduino-cli.yaml lib install "NimBLE-Arduino@2.5.2"
py tools/build_ota.py camera_boot
py tools/build_ota.py camera_app
```

安信可 ESP32-CAM 采用 DIO 40 MHz。factory 占 1280 KiB，崩溃日志占 64 KiB，两个应用槽各 1344 KiB。按参考工程 Esp32CamAP 使用 PWDN 32、RESET -1、XCLK 0（20 MHz）、SDA 26、SCL 27、D0 至 D7 分别为 5、18、19、21、36、39、34、35，VSYNC 25、HREF 23、PCLK 22。GPIO4 补光灯默认关闭。GPIO0 是相机时钟，运行时不读作升级键。

## 首次安装与恢复

只在首次部署或更换常驻 BOOT 时需要 UART。确认端口、芯片、MAC、容量后再写入。下例使用本次的自动下载板 COM3。手动下载板需在复位时将 GPIO0 拉低，正常运行之前断开下载短接。串口使用 3.3 V 逻辑电平。使用稳定供电，避免两路电源互相回灌。

```powershell
$esp = 'D:/toolchain/Arduino15/packages/esp32/tools/esptool_py/4.9.dev3/esptool.exe'
& $esp --chip esp32 --port COM3 flash_id
# 备份路径应唯一，备份含设备私有数据，不要上传。
$backup = "firmware/camera/original_$(Get-Date -Format yyyyMMdd_HHmmss).bin"
& $esp --chip esp32 --port COM3 --baud 460800 read_flash 0 0x400000 $backup
if ($LASTEXITCODE -ne 0 -or (Get-Item $backup).Length -ne 4194304) { throw 'Backup failed' }
Get-FileHash $backup
```

下列命令仅用于首次安装，会清空摄像头原固件和配置。经典 ESP32 的二级引导程序位于 0x1000。让 otadata 保持擦除状态，首次启动进入 factory。

```powershell
& $esp --chip esp32 --port COM3 --baud 460800 write_flash --erase-all --flash_mode dio --flash_freq 40m --flash_size 4MB 0x1000 firmware/camera/bootloader.bin 0x8000 firmware/camera/partitions.bin 0x10000 firmware/camera/boot.bin
```

以后仅更新常驻 BOOT 时，在分区布局一致的前提下只写 0x10000 处的 boot.bin，保留 NVS 和应用。恢复原厂时可将同一设备的完整备份从 0x0 写回，当前配置会被覆盖。

## 配网和日常升级

```powershell
py tools/ble_loop.py --board camera scan
py tools/ble_loop.py --board camera probe
py tools/wifi_setup.py --board camera
# BLE 选机和校验，局域网传输
py tools/ble_loop.py --board camera flash --transport wifi --firmware firmware/camera/app.bin
# 不需要路由器的纯 BLE 传输，支持 --repeat 2
py tools/ble_loop.py --board camera flash --transport ble --firmware firmware/camera/app.bin
# 纯局域网方式，默认 wheelcam.local:8081。也可在子命令前加 --host 和摄像头 IP
py tools/robot_loop.py --board camera probe
py tools/robot_loop.py --board camera flash --firmware firmware/camera/app.bin
py tools/robot_loop.py --board camera rollback
```

配网窗口会让目标进入 BOOT，试连成功后才保存 2.4 GHz 网络。配网结束停留在 BOOT，可继续升级或在网页选择启动 APP。未配网也能用纯 BLE 安装应用。网络变动时可重新打开窗口。进入 BOOT 或回滚会暂停预览。断电中断写入时，重启进入 BOOT 后可再次上传，或从网页启动上次应用。

混合升级先用 BLE 获取 IP 和本次 BOOT 的启动标识，断开 BLE 后上传，再按原蓝牙地址重新连接。局域网 POST 超时后工具不会自动重发，只会等待 APP 上线并核对板型、运行槽、下次启动槽和镜像摘要。若仍然超时，使用 probe 确认当前角色和槽位，再决定是否重试。

## 局域网预览

在浏览器打开 [摄像头预览](http://wheelcam.local:8081/)，不支持 mDNS 时使用 probe 返回的 IP 和 8081 端口。网页默认使用 320×240、MJPEG 连续流、均衡画质。切换选项会重连预览，无需重启设备。浏览器按访问地址记住分辨率、传输方式和画质。页面显示实际解码帧率和 JPEG 数据量，不含网络协议开销。暂停或切换到后台会释放连接。

| 选项 | 可选值 | 用途 |
| --- | --- | --- |
| 分辨率 | 160×120、320×240、640×480、800×600 | 观察运动先选 320×240，检查细节可选 800×600 |
| JPEG 画质 | 清晰（12）、均衡（22）、省流（34） | 数值越大压缩越强，画面细节越少 |
| 传输方式 | MJPEG 连续流、JPEG 逐帧 | 连续流复用一条 HTTP 连接，逐帧模式每次单独取图 |

用现有 OTA 账号访问 `/stream.mjpg?width=320&quality=22` 可接收标准 `multipart/x-mixed-replace` 视频流。单张图使用 `/capture.jpg?width=800&quality=12`。省略参数会沿用传感器当前设置。无 PSRAM 时仅提供 160 和 320 两档，使用单帧缓冲。有 PSRAM 时使用双缓冲并优先获取最新画面。保留参考程序的垂直翻转，未启用固定 IP UDP 推流或指令转发。

同一时间只有一路连续流。连续流占用相机时，其他取图请求返回 409，请暂停原页面再切换客户端。非法参数返回 400。公开的 `/api/status` 包含 `width`、`quality`、`streaming` 和 `camera_ready`，不返回密码或图像。相机初始化失败时仍可通过 BLE 和 HTTP 进入 BOOT。

预览、抓图和升级操作使用项目现有 OTA 账号，初始值见 `boot/ota_common.h`。在可信局域网内使用，建议在 BOOT 页修改默认密码。HTTP Basic 和 BLE 配网没有链路加密，不要向公网开放。改密后使用对应的 `ROBOT_PASS` 环境变量，HTTP 用户名使用 `ROBOT_USER`。

## 2026-12-28 摄像头实测

COM3 自动下载板，ESP32-D0WD-V3 v3.1，Flash 和 PSRAM 各 4 MiB。Wi-Fi MAC 为 `28:05:A5:35:43:14`，BLE 地址为 `28:05:A5:35:43:16`。完整原厂备份在本地 `firmware/camera/original_2805a5354314.bin`，共 4,194,304 字节，已由 Git 忽略。文件 SHA-256 为 `8130b467604f50443953773ce9b71b469b869d7aca8c5ecf3644aad8c17a7052`。

| 轮次 | 传输方式 | 重启后运行槽 | 结果 |
| --- | --- | --- | --- |
| 1 | BLE 选机、Wi-Fi 写入 | ota_0 | 从 factory 首装，写入 43.3 秒 |
| 2 | 纯 BLE | ota_1 | MTU 517，写入 68.3 秒 |
| 3 | 纯局域网 | ota_0 | HTTP 回读校验成功 |
| 4 | BLE 选机、Wi-Fi 写入 | ota_1 | 换用带构建时间的新版，HTTP 响应超时，BLE 和 HTTP 分别回读确认成功 |
| 5 | BLE 选机、Wi-Fi 写入 | ota_0 | 首次连接中断，确认仍在 BOOT 后重新上传，写入 45.6 秒，校验通过 |

第 5 轮 APP 大小 1,322,976 字节，单槽余量 53,280 字节。ESP-IDF 镜像内嵌 SHA-256 为 `3476351d660cb48bdea037d9a907df1e0a3f467aff369935837c888808444931`，计算时排除文件末尾 32 字节的摘要本身。设备重启后自动连回局域网，测试时 `wheelcam.local` 解析为 `192.168.31.135`。未登录访问首页和抓图接口均返回 401，登录后可连续解码 800×600 JPEG。主板固件通过编译，未刷写主板。现场仅发现摄像头广播，尚未实测两块板同时在线。

### 可调预览实测

通过局域网更新摄像头 APP，验证了连续流播放时可进入 BOOT 升级。最终镜像 1,332,272 字节，运行在 `ota_1`。原版 800×600 逐帧请求并在每帧后等待 200 ms，实测约 1.1 帧/秒。下表为新版在同一局域网中的短时测量，收到后在电脑内存解码，不保存图像。连续流每档至少测 4 秒和 8 帧，逐帧请求取消固定等待。画面内容和无线链路会影响结果。

| 分辨率 | JPEG 逐帧均衡（帧/秒） | MJPEG 均衡（帧/秒） | MJPEG 省流（帧/秒） |
| --- | ---: | ---: | ---: |
| 160×120 | 5.1 | 17.5 | 18.2 |
| 320×240 | 3.8 | 6.1 | 9.6 |
| 640×480 | 2.2 | 3.6 | 未测 |
| 800×600 | 2.2 | 2.4 | 未测 |

降分辨率或提高压缩率时，驱动返回的长度有时包含上一帧的尾部。应用跳过 JPEG 头段，从扫描数据中找到本帧结束标记再发送。复测 320×240 省流平均每帧约 3,379 字节，160×120 省流约 1,547 字节。
