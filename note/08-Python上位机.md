# Python 轮足机器人控制台

P1.2 增加桌面只读客户端和共享视频。迁移进度见 [开发接力](../HANDOFF.md)，目标架构见 [09](09-独立运行架构与开发路线.md)。

## RobotBrain 后台与桌面共享预览

先退出直连桌面、相机预览页和备用网页服务。备用网页服务也使用 8765 端口。以下命令都在仓库根目录执行。第一个 PowerShell 窗口启动后台，只需要 Python 标准库，未注册 Windows 自启。

```powershell
py -m brain.service
```

后台默认解析两块板的 .local 名称，可在此命令加下文的 `--robot` 和 `--camera` 或设置环境变量。设备未通电也能启动。后台持续轮询设备状态、BOOT 健康信息和主板遥测，只有预览时才取图。按 Ctrl+C 停止，等待线程退出的总时限为 5 秒。若系统 DNS 或网络调用仍在等待，程序会报告线程名称并结束进程。

第二个 PowerShell 窗口启动桌面客户端。首次使用先按下文安装桌面依赖。

```powershell
.\.venv\Scripts\python.exe -m brain.desktop --service
```

- 可以加 `--motion` 同时打开运动曲线，也可以在其他终端重复运行这条桌面命令。标题栏显示「RobotBrain 只读客户端」。可全屏、手动拍照、冻结曲线和导出 CSV。连接设置、参数读写、麦克风和喇叭暂不可用。
- 首个预览窗口决定分辨率、传输方式和画质。其他窗口自动跟随。多人观看时锁定这三项，暂停其他预览后可换档。暂停、最小化或关闭窗口都会释放该窗口的订阅，最后一个退出后后台停止取图，继续轮询双板。
- 两秒没有新画面会清屏并禁用拍照。后台失联时客户端显示离线并自动重试，始终只连接本机。主板离线或换代会清空旧曲线，包括冻结的样本。需要保留时请提前导出。
- 要用音频、调参或备用网页，先关闭客户端并在第一个窗口按 Ctrl+C，再开直连程序。双击 `WheelRobot.cmd` 仍进入直连模式。

### 检查后台状态

在空闲 PowerShell 窗口执行以下查询。

```powershell
$headers = @{ 'X-Wheel-Console' = '1' }
$base = 'http://127.0.0.1:8765/v1'
Invoke-RestMethod "$base/health" -Headers $headers -NoProxy
$state = Invoke-RestMethod "$base/state" -Headers $headers -NoProxy
$state.robot, $state.camera | Format-Table board,role,live,generation,age_ms,error
$state.video
$state.robot.status | Format-List
```

以上查询适用于 PowerShell 7。使用 Windows PowerShell 5.1 时去掉 `-NoProxy`，确保回环地址不走代理。直接在浏览器打开接口会缺少请求头并返回 403。后台没有网页、音频、写参、升级或运动接口。仅在可信本机用户环境使用，其他本机进程也可能读取状态和预览。

- `/v1/health` 返回协议版本、进程实例和运行毫秒数。服务存活与两块板是否在线分别判断。
- `/v1/state` 中每块板有独立的 `live`、`role` 和 `generation`。角色为 app 或 boot，离线时为 null。切换角色、掉线、固件摘要变化或检测到设备时钟回退会使代次增加。对比不同快照时先检查 `instance_id`。
- `age_ms` 是电脑自上次收到有效数据以来的毫秒数，未收到过时为 null。主板超过或等于 5 秒、摄像头超过或等于 15 秒未更新则视为超时。网络请求失败会提前标为离线。离线时 `status` 清空。相同设备时间戳不延长有效期。此处的超时仅用于状态显示，不能用作行驶看门狗。
- `error` 在线时为 null。connecting 表示首次连接，unavailable 表示暂不可达，timeout 表示数据过期，identity_mismatch 表示身份不匹配，invalid_response 表示响应无效。检查设备状态后会自动重试。
- `video.viewers` 表示当前预览订阅数，`video.settings` 是实际档位。客户端通过 `/v1/stream.mjpg` 订阅，详见 [09 第 5 节](09-独立运行架构与开发路线.md)。若端口被占用，第二实例在轮询前退出。

## Windows 桌面依赖和直连模式

在 Windows 电脑上双击仓库根目录的 `WheelRobot.cmd`。首次运行需要 Python 和 py 启动器，脚本会在仓库的 `.venv` 中安装 PySide6 Essentials 和 miniaudio，后续使用已有环境。已在 Windows、Python 3.14 验证。界面是独立的 Qt Widgets 窗口，直接连接两块设备，无需浏览器或本地 HTTP 服务。

也可以在仓库根目录手动启动。

```powershell
py -m venv .venv
.\.venv\Scripts\python.exe -m pip install -r brain\requirements.txt
.\.venv\Scripts\python.exe -m brain.desktop
```

中文朗读依赖 Windows System.Speech 和桌面版简体中文语音包，优先使用 pwsh，找不到时使用 Windows PowerShell。

### 直连设置

两块板与电脑应在同一个允许设备互访的可信局域网内。默认自动解析主板 wheelrobot.local（80）和摄像头 wheelcam.local（8081），可能需要几秒钟。一块离线时另一块仍可使用。右上角「连接设置」可以查看 IP、运行分区、编译时间和固件摘要前十位，也可以手填局域网 IPv4 地址重新连接。本次输入只在当前进程生效。

命令行支持 `--robot`、`--camera`，主板和摄像头地址也可由环境变量 `ROBOT_HOST`、`CAMERA_HOST` 指定。摄像头认证沿用 tools/robot_loop.py 的 `ROBOT_USER` 和 `ROBOT_PASS`。设备侧 HTTP 未加密，请勿映射至公网。

### 直连操作

- **实时画面**默认 320 × 240、MJPEG 连续流、均衡画质。可切换 160、320、640、800 四档宽度，无 PSRAM 时限制到 320。逐帧 JPEG 可作为备用。点「拍照」保存当前 JPEG。双击画面或按 F11 切换全屏，Esc 退出全屏。摄像头同时只接受一路连续流，请先关掉其他预览页。
- **机器人状态**显示待机、平衡、低电等状态。电量来自固件分档。点倾角、轮速或偏航数值切换曲线。CSV 导出最近采集的 30 秒样本，按主板 t_ms 去重。断线时保留上次曲线并淡化。speed 为轮角速度（rad/s），distance 为轮角（rad），yaw_angle 为有漂移的积分角（度）。数据适合观察趋势，实际采样间隔取决于网络与窗口调度。连接设置中的「主板参数」可导出只读 JSON。
- **麦克风**默认关闭。点「开始监听」将相机的 8 kHz 单声道音频送到电脑，没声音时可切换左右声道。建议戴耳机防止回授。最小化时关闭监听并暂停视频，还原后仅恢复视频。
- **喇叭**可播放提示音、朗读最多 160 个字，或选择本机 WAV、MP3、FLAC、OGG 文件立即播放前 5 秒。音量在播放前调节。文字在本机合成，按静音附近位置分为每段最多 5 秒的 16 kHz 单声道 PCM，段间可能有短暂停顿。「停止」会关闭监听并请求摄像头停止播放。关窗前请先停止，已发出的片段可能继续播完。

控制台不会自动保存音视频或遥测，打开窗口只读取主板状态。运动调试中的试调和保存需要单独确认。主板仍按原固件逻辑运行，扶正可能自动进入平衡。关闭桌面窗口会退出上位机，主板继续运行。

### 直连运动调试子窗口

桌面版点击右上角「运动调试」打开独立子窗口。也可以用 `.\.venv\Scripts\python.exe -m brain.desktop --motion` 同时打开两个窗口。再次点击会激活已有窗口。主窗口关闭时子窗口一并退出。本版不增加遥控行驶，也不切换主板的角度监测模式。

- 两个下拉框分别选择曲线。可观察俯仰角、平衡零点、俯仰偏差、俯仰角速度、轮速、轮角、偏航积分角、偏航角速度、平衡和转向输出、左右舵机指令。偏差为俯仰角减当前平衡零点，舵机指令没有位置反馈。两图共用主窗口最近 30 秒遥测，纵轴各自自动缩放。冻结后 CSV 导出冻结时段的数据，主窗口继续采样。
- 打开时自动读取一次主板参数。先「导出参数」备份最近回读的运行配置，再编辑低腿或高腿 PID、基础和摇杆平滑系数。高亮表示尚未发送。第七项 PID 没有参与当前控制计算，完整数组传输时保留该值。舵机机械限位和初始角度不开放编辑。
- 「撤销编辑」回到最近回读值。「载入初值」将本次连接首次读取的值填入编辑区。这两步均不发指令。若想恢复已试调的配置，载入后再确认临时试调或写入保存。重新读取会用主板当前配置覆盖编辑区。
- 调参时先支稳斜靠的车身，手柄回中，避开车轮和腿部。上位机在主板待机、俯仰绝对值大于 10°、车轮及角速度接近静止、电量正常且遥测新鲜时才允许提交。发送前复核固件、运行配置和遥测。主板旧接口没有原子状态检查，请在整个过程中保持车辆稳定，避免同时使用其他调参工具。
- 「临时试调」立即更新运行参数，重启恢复上次保存的值。「写入保存」会把整套当前参数存入 NVS，包括此前的临时调整。两者都先显示确认框，再提交并回读。回读只能验证运行值，持久化需要下次重启后复核。若通信中断，先重新读取核实，不要盲目重复操作。
- 输入范围是桌面端的基本检查，无法保证平衡稳定。每次宜只微调一项，支稳后再测试。手柄 Y 轴在扣除中心值前就已缩放，过大改动可造成回中仍移动，上位机会检查理论中心是否在死区内部。

调试界面和参数校验分别位于 brain/motion.py 和 brain/tuning.py。

## 备用网页版和测试

请先退出桌面版和 RobotBrain 后台，再用 `py -m brain.console` 打开 [备用网页版](http://127.0.0.1:8765/)。网页版使用 Python 标准库，建议使用新版 Edge 或 Chrome。可用 `--port` 指定本机端口。关掉所有控制台页面后，设备轮询约 10 秒后休眠，默认启动的服务约 2 分钟后退出。也可在启动窗口按 Ctrl+C。使用 `--no-browser` 时不自动打开网页，服务保持运行。

在已装好项目原有工具依赖的 Python 环境中执行 `py -W error -m unittest discover -s tools`。缺少 PySide6 时会跳过桌面测试。以下两条可分别验证后台和客户端、原生窗口。测试使用模拟双板、本机回环和内存中的合成 JPEG，无需启动后台或给设备通电。

```powershell
py -S -W error -m unittest tools.test_service tools.test_client
.\.venv\Scripts\python.exe -W error -m unittest tools.test_desktop_client
```

桌面入口是 brain/desktop.py，界面组件在 brain/widgets.py，设备通信在 brain/devices.py，音视频处理在 brain/media.py，中文语音脚本是 brain/speak.ps1。网页端位于 brain/console.py 和 brain/web。两套界面共用 Lucide 图标，许可见 brain/web/LICENSE-lucide.txt。
