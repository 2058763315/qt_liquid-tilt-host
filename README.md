# qt_liquid-tilt-host

液位与姿态传感器监测及喷淋联动上位机 —— 基于 Qt Widgets + Qt Charts 的 Modbus 主站软件，同时支持 **RS485 串口 RTU** 与 **Modbus TCP** 两种链路，轮询 1~8 号从机，实时显示液位、姿态与告警状态，并可下发喷淋、复位、阈值指令，数据本地落库（SQLite）。

![主界面（未连接状态）](docs/host-demo.png)

## 功能特性

- **双链路连接**：串口 RTU（115200 / 9600，8N1）与 Modbus TCP 共用同一套寄存器模型，界面切换即可。
- **多点轮询**：150ms 轮转读取 1~8 号从机保持寄存器（FC03），单次应答超时 600ms、不重试，掉线从机自然跳过。
- **实时表格**：每台从机一行，显示液位、倾角 X/Y、航向、状态（正常/预警/报警锁存）、喷淋、声光、手动、通讯状态，行内带独立喷淋开关。
- **液位曲线**：Qt Charts 每台从机一条曲线，近 60 个采样点滚动显示，Y 轴 0~200mm。
- **联动控制**：全部喷淋开/关（FC05 coil0）、报警复位脉冲（coil1 置 1 后 300ms 回 0）、预警/报警阈值批量下发（FC06 reg100/reg101）。
- **事件日志**：预警越限、报警锁存、报警复位、恢复、手动喷淋等跳变自动记录，按从机去抖，支持一键导出 CSV。
- **本地持久化**：SQLite 双表存储，采样点变化立即写、平时每 5s 写一条；WAL 模式掉电更安全；数据库驱动缺失时界面照常运行。

## 目录结构

```
qt_liquid-tilt-host/
├── .qtcreator/             # Qt Creator 本地工程配置（driver.pro.user：构建套件、运行设置）
├── docs/
│   └── host-demo.png       # 主界面截图
├── driver.pro              # qmake 工程文件（widgets/serialport/serialbus/charts/sql/network）
├── main.cpp                # 程序入口
├── widget.h / widget.cpp   # 主界面：连接、控制、表格、曲线、日志
├── widget.ui               # Qt Designer 界面布局
├── mbmaster.h / .cpp       # Modbus 主站封装（RTU/TCP、轮询、写线圈/寄存器）
├── dbmanager.h / .cpp      # SQLite 持久化（sensor_history / alarm_log）
├── ui_widget.h             # uic 生成的头文件
├── slave_sim_tcp.c         # 从机模拟器源码（Modbus TCP Server，模拟 8 台从机）
└── slave_sim_tcp.exe       # 预编译的 Windows 模拟器
```

## 寄存器映射

所有从机共用同一套寄存器模型。

| 地址 | 类型 | 含义 | 换算 |
|---|---|---|---|
| reg0 | 保持寄存器 | 液位 | `raw / 10` → mm |
| reg1 | 保持寄存器 | 状态字 | bit0 预警、bit1 报警锁存、bit2 喷淋、bit3 声光、bit4 手动 |
| reg2 | 保持寄存器 | 倾角 X | `int16(raw) / 100` → °（可负） |
| reg3 | 保持寄存器 | 倾角 Y | `int16(raw) / 100` → °（可负） |
| reg4 | 保持寄存器 | 航向 | `raw / 10` → °（0~359.9） |
| reg5 | 保持寄存器 | 保留 | — |
| reg100 | 保持寄存器 | 预警阈值 | mm（FC06 可写） |
| reg101 | 保持寄存器 | 报警阈值 | mm（FC06 可写） |
| coil0 | 线圈 | 手动喷淋 | FC05 写 |
| coil1 | 线圈 | 报警复位 | 写 1 触发，300ms 后写 0 |

## 构建

环境：Qt 6.11.1（MinGW 64-bit），需安装 **Qt Serial Port、Qt Serial Bus、Qt Charts、Qt SQL** 模块；C++17。

命令行构建：

```bash
qmake driver.pro
mingw32-make -j4        # Linux/macOS 用 make -j4
```

或直接用 Qt Creator 打开 `driver.pro`，选择 `Desktop Qt 6.11.1 MinGW 64-bit` 套件构建运行。

工程未显式设置 `TARGET`，按 qmake 规则取 .pro 文件名，生成的可执行文件为 `driver.exe`（Linux 下为 `driver`）。

> 部署时需把 `sqldrivers/qsqlite.dll` 等插件一并带上，否则数据库会降级为“未启用”（不影响监控功能）。

## 从机模拟器

没有真实设备时，用模拟器验证上位机全链路。

```bash
# Windows / MinGW
gcc -O2 -Wall -o slave_sim_tcp.exe slave_sim_tcp.c -lws2_32

# Linux
gcc -O2 -Wall -o slave_sim_tcp slave_sim_tcp.c -lm

# 运行（端口默认 1502）
./slave_sim_tcp.exe 1502
```

模拟器行为：

- 8 台从机同时在线，液位在 45±38mm 基线波动，叠加高频抖动与随机相位。
- 2 号、6 号额外注入周期性“积水上涨”，可稳定越过报警阈值，触发锁存、喷淋与声光。
- 倾角 X/Y 做 ±7°/±5° 摆动，航向匀速旋转。
- 收到 FC05 改写手动喷淋/复位，FC06 改写预警/报警阈值，并在控制台打印事件。

上位机侧：连接方式选 **TCP** → IP `127.0.0.1` → 端口 `1502` → 点“连接”。

## 使用流程

1. 选择连接方式：串口（选端口与波特率）或 TCP（填 IP 与端口）。
2. 点“连接”，状态栏变绿并开始轮询，从机表格与曲线自动刷新。
3. 需要时下发“预警/报警”阈值并点“下发阈值”，或点“全部喷淋”“报警复位”。
4. 观察事件日志与越限记录，点“导出CSV”留存。
5. 断开时再点一次同一按钮即可关闭链路。

## 数据库说明

数据库文件 `monitor.db` 生成在可执行程序同目录，便于随程序整体拷贝查看。

**sensor_history**（液位+姿态采样历史）

| 字段 | 说明 |
|---|---|
| id | 自增主键 |
| ts | `yyyy-MM-dd HH:mm:ss.zzz` |
| addr | 从机地址 1~8 |
| level / pitch / roll / yaw | 按传感器精度取整（0.1mm / 0.01° / 0.01° / 0.1°），避免浮点尾数噪声 |
| warn / alm / spray / alarm / man | 5 个状态标志位 |

**alarm_log**（报警与事件日志）

| 字段 | 说明 |
|---|---|
| id | 自增主键 |
| ts | `yyyy-MM-dd HH:mm:ss` |
| level | 级别：信息 / 预警 / 报警 / 复位 / 恢复 |
| msg | 事件描述（含从机地址与液位值） |

写入策略：状态位变化点立即入库，平稳时每台从机每 5s 一条；日志与界面表格逐条同步。

## 备注

- 串口模式为 8 数据位、无校验、1 停止位，波特率下拉提供 115200、9600。
- 启动时自动枚举当前可用串口，没有可用端口时下拉显示“未发现串口”，此时点连接会提示错误。
- 界面默认参数：IP `127.0.0.1`、TCP 端口 `1502`、波特率 `115200`、预警 `20mm`、报警 `100mm`（与模拟器初始阈值一致）。
- 阈值输入框范围为预警 10\~199mm、报警 11\~200mm。
- 阈值下发按 1\~8 号逐台写，模拟器侧限制 1\~2000mm 范围，越界值会被忽略。
- 曲线窗口固定 60 点，横轴随采样计数滚动，长时间运行内存占用恒定。
