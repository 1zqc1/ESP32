# 匠伴 · ESP32 装配实训台

匠伴是面向装配教学的桌面实训台。当前 ESP32-S3 单槽原型将到位开关与称重结果结合，判断模块是否插入、重量是否合格，通过 OLED 和串口反馈结果。实训方案还包含温控风扇与光控补光灯。[参赛方案 PDF](docs/匠伴参赛方案.pdf) · [可编辑 Word 版](docs/匠伴参赛方案.docx) · [方案架构图](docs/jiangban_architecture.png)

## 实测进度（2026-12-05）

| 模块 | 已完成 | 当前边界 |
| --- | --- | --- |
| 单槽装配核验 | 松开拨杆得到 `NOT_INSERTED`，按下拨杆且空盘得到 `WRONG_WEIGHT`。以手机演示时连续 8 次得到 `PASS` | 演示区间为 195～205 g，需按正式模块实测设置。相同重量的模块还需要身份识别 |
| HX711 称重 | 按手机参考值 200 g 标定，首次取下后空盘为 0.17～0.45 g；重新放置手机测得 202.74～203.31 g | 去皮和系数保存在 ESP32 的 NVS，已实测复位后自动加载。合格区间需每次开机设置。手机参考值仅用于演示 |
| 温度与光照 | DHT11 曾连续返回 29.0～29.5 °C。BH1750 遮挡前为 123.3～126.7 lx，遮挡后为 0.0 lx，移开后恢复至 126.7～135.0 lx | 光照通过串口输出；补光灯的自动点亮、熄灭待接入 |
| 12 V 风扇 | 通过 TXS0108E 验证了 PWM 调速和测速回读。100% 占空比实测 6,720～6,795 RPM，60% 实测 4,380～4,425 RPM | 自动模式按温度启停，串口可手动设置占空比 |
| LU-03T 语音控扇 | ESP32 已加入离线语音指令处理，支持开启、关闭、中速、恢复自动温控及查询测速状态。LU-03T 已通过 CH340 烧录定制固件 | 命令可配置固定回复语。根据 ESP32 返回的测速状态播报，需要在 LU-03T 的 SDK 实现接收及音频播放 |
| 联网与对话 | ESP32 已通过手机热点连上 `test.mosquitto.org:1883`，客户端已收到工位状态、重量、温度及风扇遥测 | DeepSeek 终端已提供，实物数据到模型回复的完整链路待验证 |

方案中的 ESP32-P4、四个插槽、模块身份识别、视觉取件和触屏步骤指导属于后续阶段。

## 构建与串口

使用 VS Code 的 PlatformIO 扩展打开仓库根目录，或在已安装 PlatformIO Core 的终端执行：

```sh
pio run -e jiangban-s3
pio device list
pio run -e jiangban-s3 -t upload --upload-port COM16
pio device monitor --port COM16 --baud 115200
```

实测板通过 CH343 的 UART USB 接口连接，Windows 枚举为 `COM16`。请按本机枚举结果替换端口。工程入口 [src/main.cpp](src/main.cpp) 编译[匠伴主程序](JiangbanSlotTest.ino)，依赖与板型见 [platformio.ini](platformio.ini)。默认配置可离线使用传感器。

## ESP32-S3 逐引脚接线

表中 GPIO 编号对应开发板丝印上的 I/O 编号。OLED 和 BH1750 的 SDA、SCL 分别并接。

| ESP32-S3 引脚 | 接到哪里 | 用途 |
| --- | --- | --- |
| GPIO4 | 到位开关的 NO（常开）端，开关 COM 接 GND | 按下时拉低，串口显示 `slot=1` |
| GPIO5 | HX711 的 DOUT（或 DT） | 称重数据输入 |
| GPIO6 | HX711 的 SCK（或 CLK） | 称重时钟输出 |
| GPIO7 | TXS0108E 的 A5 | 读取从 B5 传入的风扇测速脉冲 |
| GPIO8 | OLED SDA、BH1750 SDA | I²C 数据 |
| GPIO9 | OLED SCL、BH1750 SCL | I²C 时钟 |
| GPIO10 | TXS0108E 的 A6 | PWM 由 A6 经 B6 送到风扇 |
| GPIO11 | DHT11 的 DATA（或 OUT） | 温度数据输入 |
| GPIO17 | LU-03T 的 B6（RX） | ESP32 UART1 发送语音指令结果 |
| GPIO18 | LU-03T 的 B7（TX） | ESP32 UART1 接收语音指令 |
| 3V3 | HX711、OLED、BH1750、DHT11 的 VCC 可接同一条 3.3 V 供电轨 | 传感器供电及 3.3 V 逻辑 |
| GND | 各模块 GND、开关 COM、TXS0108E GND、风扇电源负极、LU-03T 的 5 V 电源负极 | 所有模块共地 |

称重传感器的四根线按传感器标注接入 HX711。激励正负接 `E+`、`E-`，信号正负接 `A+`、`A-`。按型号核对线色。BH1750 模块若引出 ADDR，低电平对应 `0x23`，高电平对应 `0x5C`，固件会尝试这两个地址。OLED 支持 `0x3C` 和 `0x3D`。

### 12 V 风扇与 TXS0108E

以下线色按本台实测的 Delta AFB0412VHA（12 V、0.12 A）填写。

| 引脚或导线 | 接到哪里 |
| --- | --- |
| 风扇红线 | 独立电源的 +12 V |
| 风扇黑线 | 12 V 电源负极，接系统公共 GND |
| 风扇黄线 | TXS0108E B5，经过 A5 到 GPIO7 |
| 风扇蓝线 | TXS0108E B6，由 GPIO10 经 A6 驱动 |
| TXS0108E VA | 电源模块的 3.3 V |
| TXS0108E VB | 电源模块的 5 V |
| TXS0108E OE | 与 VA 同一条 3.3 V 电源轨 |
| TXS0108E GND | 系统公共 GND |

**12 V 只接风扇电源。** GPIO7 和 GPIO10 接电平转换板的 A 侧。PWM 为 25 kHz、非反相输出。转速由 GPIO7 的脉冲计算，当前按每转 2 个脉冲换算。OLED、BH1750 等模块的供电请按上表连接到 3.3 V。

自动模式下，温度达到 28.0 °C 时请求 100% 占空比，降到 27.3 °C 时请求 0%，两次自动启停至少间隔 5 秒。温度无效时请求 100%。在串口发送 `fan 60` 可手动设为 60%，发送 `fan auto` 恢复自动模式，发送 `tachdiag` 检查 GPIO7 的脉冲。串口的 `duty_pct` 是 PWM 占空比，`rpm` 是实测转速。

## LU-03T 离线语音控扇

LU-03T 使用稳压 5 V 供电，与 ESP32 共地，串口信号为 3.3 V。它通过 UART1（115200、8N1）发送指令，ESP32 复用现有的温控、PWM 和测速逻辑。USB 调试串口继续使用 115200 波特率。

当前语音固件的唤醒词是「你好小智」。唤醒后说「风扇中速」，ESP32 收到指令时会打印 `[VOICE] command=03 reply=13`，随后可用 `[FAN]` 核对占空比和转速。说「自动调速」恢复温控。语音模组的命令词、UART 参数、返回码和单独烧录流程见 [LU-03T 接线与配置](LU03T.md)。

## 复现一次单槽核验

1. 空盘、松开开关，等串口中的 `raw` 稳定后发送 `tare`。每条串口命令以换行结束。
2. 放入已知重量的参考物，稳定后发送 `cal <克数>`，例如 `cal 200`。已有有效标定时可跳过前两步。
3. 发送 `range 195 205` 设置本次手机演示的允许区间。按住开关并放上参考物应显示 `PASS`，保持按住并取走参考物应显示 `WRONG_WEIGHT`，松开开关应显示 `NOT_INSERTED`。

`SETTLING` 表示正在等待采样稳定，`NEED_SETUP` 提示检查标定与重量区间，`HX711_ERROR` 提示先检查称重板和接线。

## Wi-Fi 热点配置

开启手机的 2.4 GHz 热点。在仓库根目录把 [secrets.example.h](secrets.example.h) 复制为 `secrets.h`。使用 Windows PowerShell 时可执行：

```powershell
Copy-Item secrets.example.h secrets.h
```

用编辑器打开 `secrets.h`，把下列示例的引号内内容替换为手机设置中显示的热点名称和密码。名称区分大小写，空格也要一致。

```cpp
constexpr char WIFI_SSID[] = "你的热点名称";
constexpr char WIFI_PASSWORD[] = "你的热点密码";
```

再用上面的 PlatformIO 命令重新编译、烧录。串口出现 `[WiFi] IP ...` 时，表示 ESP32 已接入热点并获取 IP。Git 忽略 `secrets.h`，实际热点密码保存在本机。保持模板的 Wi-Fi 名称为空时，可离线运行传感器和装配核验。

## MQTT 固件与 MQTTX 设置

配置模板已预填本台验证过的公开测试服务器。若改用其他服务器，在本地 `secrets.h` 修改 `MQTT_HOST`、`MQTT_PORT`、`MQTT_USER` 和 `MQTT_PASSWORD`，让固件和客户端使用同一服务器。

| 字段 | MQTTX 填写值 |
| --- | --- |
| 服务器地址 | 左侧选择 `mqtt://`，右侧输入 `test.mosquitto.org` |
| 端口 | `1883` |
| 用户名、密码 | 留空 |
| SSL/TLS | 关闭 |
| MQTT 版本 | `3.1.1` |
| Client ID | 使用 MQTTX 自动生成的 ID |
| 订阅主题 | `jiangban/bench01/telemetry` |
| QoS | `0` |

连接后点「新建订阅」，填入表中主题。串口显示 `[MQTT] connected state=0` 后，MQTTX 约每两秒会收到一条 JSON，包含设备编号、工位、插入状态、净重、装配判定、温度、风扇启停请求及实测转速。BH1750 的 `[LIGHT] lux=…` 当前通过串口输出。该 MQTT 服务器为公开测试服务，请仅发送演示数据。

## DeepSeek 终端

```sh
python -m pip install "paho-mqtt>=2,<3"
python deepseek_chat.py
```

[终端脚本](deepseek_chat.py) 使用相同 MQTT 配置，支持环境变量 `MQTT_HOST`、`MQTT_PORT`、`MQTT_USER`、`MQTT_PASSWORD` 和 `MQTT_TOPIC` 覆盖。DeepSeek 密钥可在启动时隐藏输入，也可通过 `DEEPSEEK_API_KEY` 设置。用 `DEEPSEEK_MODEL` 指定账号可用的模型。输入 `/data` 查看最近快照，直接提问会将快照随问题发送给模型，输入 `/quit` 退出。

## 分项调试

[diagnostics/](diagnostics/) 收录五份独立草图。01 用于温湿度读取，02 用 LED 演示温控启停，03 用于风扇驱动、测速及堵转重试，04 用于 DHT 引脚诊断，05 用于温度统计和绘图。它们有各自的引脚定义，单独使用时请按对应文件头部核对接线。
