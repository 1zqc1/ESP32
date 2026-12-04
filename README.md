# 匠伴 · ESP32 装配实训台

匠伴是面向装配教学的桌面实训台。当前 ESP32-S3 单槽原型将到位开关与称重结果结合，判断模块是否插入、重量是否合格，通过 OLED 和串口反馈结果。实训方案还包含温控风扇与光控补光灯。[参赛方案 PDF](docs/匠伴参赛方案.pdf) · [可编辑 Word 版](docs/匠伴参赛方案.docx) · [方案架构图](docs/jiangban_architecture.png)

## 实测进度（2026-12-04）

| 模块 | 已完成 | 当前边界 |
| --- | --- | --- |
| 单槽装配核验 | 松开拨杆得到 `NOT_INSERTED`，按下拨杆且空盘得到 `WRONG_WEIGHT`。以手机演示时连续 8 次得到 `PASS` | 演示区间为 195～205 g，需按正式模块实测设置。相同重量的模块还需要身份识别 |
| HX711 称重 | 按手机参考值 200 g 标定，首次取下后空盘为 0.17～0.45 g；重新放置手机测得 202.74～203.31 g | 去皮和系数保存在 ESP32 的 NVS，已实测复位后自动加载。合格区间需每次开机设置。手机参考值仅用于演示 |
| 温度与光照 | DHT11 曾连续返回 29.0～29.5 °C。BH1750 遮挡前为 123.3～126.7 lx，遮挡后为 0.0 lx，移开后恢复至 126.7～135.0 lx | 光照通过串口输出；补光灯的自动点亮、熄灭待接入 |
| 12 V 风扇 | 已验证独立供电起转、固件产生温控请求，以及 GPIO7 响应人工触碰产生的脉冲 | 实际测速曾为零或异常高值。蓝线对地直流读数约 4.43 V，信号峰值和线序待确认。TXS0108E 电平转换及 PWM 实物联调待验证 |
| 联网与对话 | 固件包含 Wi-Fi 重连及 MQTT 遥测；Python 终端工具可订阅快照并随提问发给 DeepSeek | 当前记录尚未验证从实物发布、终端订阅到模型回复的完整链路 |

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

## 接线与读数

| 模块 | 集成固件接线 |
| --- | --- |
| 到位开关 | 常开触点跨接 GPIO4 和 GND，按下为 `slot=1` |
| HX711 | DOUT → GPIO5，SCK → GPIO6，数字信号使用 3.3 V 电平 |
| OLED 与 BH1750 | 共用 I²C，SDA → GPIO8，SCL → GPIO9。OLED 地址为 0x3C 或 0x3D，BH1750 支持 0x23 或 0x5C |
| DHT11 | DATA → GPIO11 |
| 风扇 | GPIO7 为测速输入，固件按每转两个脉冲换算。GPIO10 为 PWM 控制，现有固件按外部 N 沟道 MOSFET 反相驱动设计 |

风扇使用独立 12 V 供电，与 ESP32 共地。**12 V 仅接风扇供电端。** 本机风扇的蓝线须先确认测速输出规格并适配到 3.3 V 逻辑，再接 GPIO7。温度达到 28.0 °C 时固件请求开启风扇，降到 27.3 °C 时请求关闭。串口的 `request` 是控制请求，`rpm` 来自独立测速输入。

## 复现一次单槽核验

1. 空盘、松开开关，等串口中的 `raw` 稳定后发送 `tare`。每条串口命令以换行结束。
2. 放入已知重量的参考物，稳定后发送 `cal <克数>`，例如 `cal 200`。已有有效标定时可跳过前两步。
3. 发送 `range 195 205` 设置本次手机演示的允许区间。按住开关并放上参考物应显示 `PASS`，保持按住并取走参考物应显示 `WRONG_WEIGHT`，松开开关应显示 `NOT_INSERTED`。

`SETTLING` 表示正在等待采样稳定，`NEED_SETUP` 提示检查标定与重量区间，`HX711_ERROR` 提示先检查称重板和接线。

## MQTT 与 DeepSeek 终端

将 [secrets.example.h](secrets.example.h) 复制为同目录的 `secrets.h`，填写自己的 Wi-Fi 与 MQTT 配置后重新编译、烧录。Git 忽略本地 `secrets.h`。固件约每两秒向 `jiangban/bench01/telemetry` 发布工位、槽位、重量、核验状态、温度和风扇信息。BH1750 的 `[LIGHT] lux=…` 目前只在串口输出。

```sh
python -m pip install "paho-mqtt>=2,<3"
python deepseek_chat.py
```

[终端脚本](deepseek_chat.py) 使用相同 MQTT 配置，支持环境变量 `MQTT_HOST`、`MQTT_PORT`、`MQTT_USER`、`MQTT_PASSWORD` 和 `MQTT_TOPIC` 覆盖。DeepSeek 密钥可在启动时隐藏输入，也可通过 `DEEPSEEK_API_KEY` 设置。用 `DEEPSEEK_MODEL` 指定账号可用的模型。输入 `/data` 查看最近快照，直接提问会将快照随问题发送给模型，输入 `/quit` 退出。

## 分项调试

[diagnostics/](diagnostics/) 收录五份独立草图。01 用于温湿度读取，02 用 LED 演示温控启停，03 用于风扇驱动、测速及堵转重试，04 用于 DHT 引脚诊断，05 用于温度统计和绘图。它们有各自的引脚定义，单独使用时请按对应文件头部核对接线。
