
<p align="center">
  <img src=".github/assets/banner.png" width="100%" alt="小e · ESP32-S3 宿舍电量助手">
</p>

<h1 align="center">🔋 小 e · ESP32-S3 固件</h1>

<p align="center">
  <strong>把宿舍剩余电量，做成一颗能摸得到的电池。</strong>
  <br>
  一块 172 × 320 的小屏，插上电就能自己联网取数。
  <br>
  不显示电量的时候，它还是一台小唱片机、一个相框，以及桌角的一盏氛围灯。
</p>

<p align="center">
  <a href="https://github.com/GUY-ATM/Electricity-Firmware/releases/latest">
    <img src="https://img.shields.io/github/v/release/GUY-ATM/Electricity-Firmware?style=flat-square&color=4285F4&label=Release" alt="Release">
  </a>
  <a href="https://github.com/GUY-ATM/Electricity-Firmware/releases">
    <img src="https://img.shields.io/github/downloads/GUY-ATM/Electricity-Firmware/total?style=flat-square&color=34A853&label=Downloads" alt="Downloads">
  </a>
  <img src="https://img.shields.io/badge/License-GPL--3.0-2ecc71?style=flat-square" alt="GPL-3.0">
  <img src="https://img.shields.io/badge/MCU-ESP32--S3-E7352C?style=flat-square&logo=espressif&logoColor=white" alt="ESP32-S3">
  <img src="https://img.shields.io/badge/Arduino--ESP32-3.3.12-00979D?style=flat-square&logo=arduino&logoColor=white" alt="Arduino-ESP32">
  <img src="https://img.shields.io/badge/LVGL-9.5-2F7FD8?style=flat-square" alt="LVGL">
</p>

<p align="center">
  <a href="https://github.com/GUY-ATM/Electricity-App">
    <img src="https://img.shields.io/badge/📱%20Android%20App-Electricity--App-4285F4?style=flat-square" alt="Android App">
  </a>
  <a href="https://github.com/GUY-ATM/PhoneMusicController">
    <img src="https://img.shields.io/badge/🖥️%20Desktop-PhoneMusicController-7C5CFF?style=flat-square" alt="Desktop">
  </a>
</p>

<br>

> [!NOTE]
> **关于项目**
>
> 本仓库是「小 e · 宿舍电量助手」的 ESP32-S3 设备端固件。
>
> 设备负责 Wi-Fi 联网取数、数据缓存、屏幕渲染、壁纸播放和媒体中继。
> Android App 与电脑端通过 BLE 与设备交互。
>
> 三端通过统一的通信协议协同工作，协议定义分别对应 `src/ble_bridge.h` 和 `src/media_relay.h`。修改通信协议时，需要同步更新固件、App 和电脑端。

---

## ✨ Features

<p align="center">
  <strong>一块屏幕，不止一种用途。</strong>
</p>

| 功能 | 说明 |
|:---|:---|
| 🔋 **动态电池液面** | 172 × 320 竖屏显示，304 px 满量程液柱，实时呈现剩余电量。支持 `shell` / `gap` 两套外观布局。 |
| 🌐 **独立联网取数** | 江夏版通过 Wi-Fi / HTTPS 获取宿舍电量，取数完成后关闭 Wi-Fi，降低待机功耗。 |
| 🖼️ **静态 / 动态屏保** | 支持图片与动图上传，采用 WPAK 分片传输，存储于 9.9 MB 独立分区，掉电不丢失。 |
| 🎵 **蓝牙媒体中继** | 同步手机音乐封面、歌词和播放进度，支持唱片机风格媒体界面、切歌和电脑端遥控。 |
| 💡 **动态氛围灯** | 底部 6 颗 WS2812B，根据音乐封面取色动态变化，并进行亮度限制与 120 mA 电流预算控制。 |
| ⌨️ **双按键交互** | 两个物理按键完成页面切换、音乐控制和屏幕开关，支持背光渐变动画。 |
| 🧩 **双版本固件** | 一套源码，通过 `FW_EDITION` 切换江夏版与社区版，配套 App 无需安装不同版本。 |

### Display Modes

| 页面 | 功能 |
|:---|:---|
| 🔋 Battery | 电量液柱、剩余度数、预计可用天数 |
| 🖼️ Screensaver | 静态图片、动态壁纸 |
| 🎵 Music | 唱片转盘、唱臂、歌词、播放进度 |
| ⬛ Black Screen | 渐变熄屏、完整画面绘制后亮屏 |

---

## 🧩 System Architecture

设备作为整个系统的核心节点，负责电量获取、显示渲染以及手机与电脑之间的媒体通信。

```text
┌──────────────────────┐
│    Dorm Electricity  │
│      API / HTTPS     │
└──────────┬───────────┘
           │ Wi-Fi
           │ 周期性取数
           ▼
┌──────────────────────────────┐
│         Xiao e               │
│          ESP32-S3            │
│                              │
│  Battery Data / NVS Cache    │
│  LVGL Display / Wallpaper    │
│  Media Relay / Ambient Light │
└──────────────┬───────────────┘
               │
               │ BLE GATT
               │
       ┌───────┴────────┐
       │                │
       ▼                ▼
┌──────────────┐  ┌──────────────────┐
│ Android App  │  │ Desktop Client   │
│              │  │                  │
│ Device Setup │  │ PhoneMusic       │
│ Battery Data │  │ Controller       │
│ Wallpaper    │  │ Media Control    │
└──────────────┘  └──────────────────┘
```

### Communication

**电量与设备配置**

- `data`：设备状态数据，包括电量、百分比、预计天数、亮度、颜色、校准参数、房间信息等。
- `cmd`：App 下发设备配置和控制指令。
- `ack`：设备返回实际生效的参数。
- `pending`：标记已经写入 NVS，但屏幕尚未完成应用的配置。

主要字段：

```text
kwh / percent / days
bright / poll / color / cal
bld / flr / room
vbat / disp
```

**数据获取与设备职责**

学校接口地址、学校编号和容量上限均由固件侧管理。App 不直接访问第三方电量接口，只负责下发楼栋、楼层、门牌号等房间配置。

---

## 🧠 One Codebase, Two Editions

通过 `firmware_config.h` 中的 `FW_EDITION` 宏切换固件版本。

| 版本 | 宏定义 | 广播标识 | 数据来源 |
|:---|:---:|:---:|:---|
| 江夏版 | `1` | `ed=jx` | 福建江夏学院宿舍剩余电量 |
| 社区版 | `0` | `ed=sq` | 设备自身电池电量 |

### 江夏版 · Campus Edition

- 通过 Wi-Fi 连接学校电量接口。
- 支持楼栋、楼层、房间配置。
- 支持宿舍电量容量设置。
- 开机联网取数，完成后关闭 Wi-Fi。

### 社区版 · Community Edition

- 不连接 Wi-Fi。
- 使用板载电池电压计算电量百分比。
- 不需要配置宿舍房间。
- 适合独立供电的桌面显示场景。

设备连接 BLE 后发送：

```json
{
  "type": "hello",
  "ed": "jx"
}
```

其中 `ed` 用于标识固件版本。App 根据版本自动切换对应的界面和功能。

社区版使用当前电池电压作为主要数字展示，并隐藏楼栋、查询频率、宿舍容量等专属配置。

---

## 🖥️ Hardware

### Hardware Configuration

| 模块 | 型号 / 参数 | 说明 |
|:---|:---|:---|
| MCU | ESP32-S3-WROOM-1-N16R8 | 16 MB Flash + 8 MB OPI PSRAM |
| Display | ST7789 | 1.47″ / 172 × 320 / RGB565 |
| Backlight | GPIO47 | LEDC / 20 kHz / 8 bit |
| Button 1 | GPIO1 | 页面切换 / 下一曲 |
| Button 2 | GPIO2 | 熄屏 / 亮屏 |
| Battery ADC | GPIO5 / ADC1 | 10 kΩ + 15 kΩ 分压 |
| Ambient Light | GPIO7 | 6 × XL-3528RGBW-2812B |
| Battery | YC602535-S | 3.7 V / 600 mAh |

> [!IMPORTANT]
> **Flash 容量要求：16 MB**
>
> 动态壁纸使用独立分区，动画分区约占 9.9 MB，因此不能使用 8 MB Flash 版本替代。

### Display Parameters

- 分辨率：172 × 320
- 色彩格式：RGB565
- 屏幕驱动：ST7789
- UI 框架：LVGL 9.5
- 图片编码：JPEG
- 动态壁纸：WPAK 分片存储与播放

### Hardware Notes

- GPIO5 使用 ADC1，避免 Wi-Fi 工作期间 ADC2 的使用限制。
- 电池采样使用 10 kΩ / 15 kΩ 分压，4.2 V 满电时 ADC 输入约 1.68 V。
- 背光由 GPIO47 的 LEDC 独立管理，不使用 TFT_eSPI 的 `TFT_BL`。
- 氛围灯使用 GPIO7，通过 RMT 实现 WS2812B 时序控制。

---

## 🚀 First Boot

### 江夏版首次配置

1. 烧录固件并启动设备，初次启动显示空液柱。
2. 打开「小 e」App，进入 ESP32 设置。
3. 下发 Wi-Fi 名称与密码。
4. 配置宿舍楼栋、楼层和门牌号。
5. 两项配置齐全后，设备自动联网查询电量。
6. 获取有效数据后，液柱自动显示剩余电量。

**注意事项：**

- Wi-Fi 仅支持 2.4 GHz。
- Wi-Fi 配置与房间配置均保存在 ESP32-S3 NVS。
- 两分钟没有收到 App 指令时，设备会关闭 Wi-Fi 以降低功耗。
- Wi-Fi 关闭后，蓝牙仍然可以正常连接。
- 空液柱表示暂无有效读数，并不代表 0% 电量。

---

## 🛠️ Build & Flash

### Development Environment

| 项目 | 要求 |
|:---|:---|
| IDE | Arduino IDE 2.x |
| Board Package | Arduino-ESP32 3.3.12 |
| Board | ESP32S3 Dev Module |
| Flash Size | 16 MB (128Mb) |
| PSRAM | OPI PSRAM |
| Flash Mode | QIO 80MHz |
| Upload Speed | 115200 |
| LVGL | 9.5 |

> [!WARNING]
> 当前工程以 Arduino-ESP32 3.3.12 为开发与验证环境。不要随意升级到 4.x，HAL 与编译参数变化可能导致 TFT_eSPI / LVGL 适配异常。

### Dependencies

- LVGL 9.x
- TFT_eSPI
- ArduinoJson
- TJpg_Decoder

### Download Prebuilt Firmware

不想自行编译，可以直接前往：

<p align="center">
  <a href="https://github.com/GUY-ATM/Electricity-Firmware/releases/latest">
    <img src="https://img.shields.io/badge/Download-Firmware%20Release-4285F4?style=for-the-badge&logo=github" alt="Download Firmware">
  </a>
</p>

| 固件文件 | 版本 |
|:---|:---|
| `jx.bin` | 江夏版 |
| `nojx.bin` | 社区版 |

发布的固件为 16 MB 完整镜像，使用烧录工具时，地址填写 `0x0`。

### Configuration Before Flashing

**1. LVGL 配置**

文件：`lv_conf.h`

仓库已提供对应配置：

- LVGL 9.5
- 16 bit 色深
- 172 × 320 分辨率

确保 Arduino IDE 使用仓库中的配置文件。

**2. TFT_eSPI 配置**

文件：`User_Setup.h`

- 选择 ST7789 驱动。
- 配置屏幕尺寸 172 × 320。
- 按实际硬件接线配置 SPI 引脚。
- 注释 `TFT_BL`，避免与固件 LEDC 背光控制冲突。

**3. 固件版本配置**

文件：`firmware_config.h`

修改：

```cpp
#define FW_EDITION 1
```

`1` 为江夏版，`0` 为社区版。

### Partition Scheme

推荐使用仓库提供的：

[`partitions.csv`](partitions.csv)

其中动画分区从 `0x610000` 开始，预留约 9.9 MB 独立存储空间。

---

## 🏫 School Adaptation

适配其他学校主要修改电量接口和房间映射规则。

### 1. 电量接口

文件：

[`src/battery_data.cpp`](src/battery_data.cpp)

涉及常量：

| 常量 | 用途 |
|:---|:---|
| `kQueryUrl` | 请求地址 |
| `kQueryHost` | 请求主机 |
| `kQueryProductIds` | 产品编号 |
| `kQuerySchool` | 学校标识 |
| `kQueryBusiness` | 业务参数 |
| `kQueryMethod` | 请求方法 |

接口相关参数采用按字节异或存储，通过 `decode_query_text()` 解码。

### 2. 楼栋映射

函数：

```cpp
map_building()
```

江夏版当前规则为 1–13 号楼统一增加 27，其余编号保持原样。

### 3. 房间验证

函数：

```cpp
build_roomverify()
```

当前格式：

```text
1-<楼栋>--<楼层>-<房间>
```

### 4. 电量容量

文件：

[`firmware_config.h`](firmware_config.h)

配置项：

```cpp
BATTERY_CAPACITY_KWH
```

默认宿舍容量为 80 kWh，运行时可由 App 调整至 20–500 kWh。

> [!IMPORTANT]
> 修改楼栋映射与房间验证规则时，App 侧必须同步修改，确保两端使用一致的映射算法。

---

## ⌨️ Physical Buttons

| 当前状态 | GPIO1 | GPIO2 |
|:---|:---|:---|
| 电池页面 | 切换至屏保 | 熄屏 / 亮屏 |
| 屏保页面 | 返回电池页面 | 熄屏 / 亮屏 |
| 媒体页面 | 下一曲 | 熄屏 / 亮屏 |
| 黑屏状态 | 切换页面并唤醒 | 保持黑屏 |

### Backlight Animation

- 熄屏：约 600 ms 渐变，背光逐渐变暗。
- 亮屏：先完成页面绘制，再启动背光。
- 页面切换唤醒：约 100 ms。
- 亮屏完整绘制与背光启动：约 620 ms。

---

## 📡 BLE Protocol

设备提供两个 BLE 服务。

### Battery & Device Service

| 项目 | UUID | 属性 |
|:---|:---|:---|
| Service | `0xB470` | 主服务 |
| Data | `0xB471` | Notify |
| Command | `0xB472` | Write |
| ACK | `0xB473` | Notify |
| Wallpaper | `0xB474` | 壁纸传输 |
| Progress | `0xB475` | 传输进度 |

### Media Relay Service

| 项目 | UUID | 用途 |
|:---|:---|:---|
| Service | `0xFFF0` | 媒体服务 |
| Command | `0xFFF1` | 下行控制 |
| Event | `0xFFF2` | 事件 |
| Report | `0xFFF3` | 上行报告 |
| State | `0xFFF4` | 媒体状态 |

### Media Packet Types

| 类型 | 方向 | 功能 |
|:---|:---|:---|
| `0x80` | 上行 | 播放状态 |
| `0x81` | 上行 | 封面 |
| `0x82` | 上行 | 歌词与文字 |
| `0x01–0x08` | 下行 | 媒体控制 |
| `0x10` | 下行 | 请求状态 |
| `0x11` | 下行 | 请求重发封面 |
| `0x12` | 下行 | 能力位 |
| `0x83` | 下行 | 停止媒体中继 |

**连接参数**

- 广播名称：`XiaoE`
- MTU：247
- 媒体状态帧：JSON
- JSON 帧通过首字节 `{` 识别。

---

## 📂 Project Structure

| 文件 / 目录 | 职责 |
|:---|:---|
| `battery_ino.ino` | 主入口、初始化、LVGL 刷屏与主循环 |
| `firmware_config.h` | 版本开关与编译期参数 |
| `lv_conf.h` | LVGL 9.5 配置 |
| `partitions.csv` | Flash 分区配置 |
| `src/battery_data.cpp` | Wi-Fi 取数、休眠、NVS 缓存 |
| `src/ble_bridge.cpp` | BLE 服务、指令解析与数据同步 |
| `src/media_relay.cpp` | 媒体中继、状态与指令转发 |
| `src/media_view.cpp` | 唱片机界面、歌词与进度渲染 |
| `src/media_store.cpp` | WPAK 壁纸存储与分片接收 |
| `src/display_mode.cpp` | 电池、屏保、媒体和黑屏状态管理 |
| `src/ui_theme.cpp` | 主题配色与 RGB565 颜色校准 |
| `src/ambient_light.cpp` | 氛围灯取色与动态效果 |
| `src/backlight.cpp` | LEDC 背光渐变控制 |
| `src/ui/` | LVGL Designer 页面代码及回调 |

---

## ⚠️ Development Notes

开发过程中需要特别注意的几个硬件与软件限制：

| 问题 | 原因与处理 |
|:---|:---|
| 背光控制失效 | TFT_eSPI 的 `TFT_BL` 与 LEDC 争用 GPIO，必须关闭 TFT_eSPI 背光控制 |
| PSRAM 异常 | N16R8 必须配置 OPI PSRAM，错误配置可能导致媒体页异常或重启 |
| BLE 数据发送失败 | MTU 247 时，单帧 data 上限为 244 字节，超出可能导致整帧 Notify 无法发送 |
| Wi-Fi 握手失败 | 126 KB 媒体常驻缓冲需要在 `battery_data_init()` 前预留 |
| 上电背光闪烁 | 背光 GPIO 复位阶段存在上拉状态，需要在 `initVariant()` 中提前拉低 |
| 编译环境异常 | 优先使用 Arduino-ESP32 3.3.12 复现问题 |

**BLE 数据长度注意事项**

MTU 为 247 时，单次 GATT Notification 的有效负载上限为：

```text
247 - 3 = 244 bytes
```

因此 `fit` 等字段采用单字符 `s` / `g` 缩写，避免长字符串导致数据帧超过限制。

---

## 🔗 Related Projects

<p align="center">
  <a href="https://github.com/GUY-ATM/Electricity-App">
    <img src="https://img.shields.io/badge/Android-Electricity--App-4285F4?style=for-the-badge&logo=android&logoColor=white" alt="Electricity App">
  </a>
  <a href="https://github.com/GUY-ATM/PhoneMusicController">
    <img src="https://img.shields.io/badge/Desktop-PhoneMusicController-7C5CFF?style=for-the-badge&logo=windows&logoColor=white" alt="PhoneMusicController">
  </a>
</p>

| 项目 | 说明 |
|:---|:---|
| [Electricity-App](https://github.com/GUY-ATM/Electricity-App) | Android 配套应用，设备管理、电量查看、壁纸上传与媒体控制 |
| [PhoneMusicController](https://github.com/GUY-ATM/PhoneMusicController) | 电脑端手机媒体控制程序 |

---

## 🤝 Contributing

欢迎提交 Issue 和 Pull Request。

如果涉及 BLE 通信协议修改，请同步检查：

1. ESP32-S3 固件。
2. Android App。
3. PhoneMusicController 电脑端。

提交修改时，建议附上实物运行截图、串口日志或 BLE 通信记录。

---

## 📄 License

本项目采用 **GPL-3.0** 开源协议。

`src/ui/**` 下的页面代码由 BEKEN LVGL Designer 生成，文件头保留 BekenCorp 版权声明，分发时请一并保留。

详细许可信息见项目相关文件。

<p align="center">
  <br>
  <strong>先看好电，再放首歌。</strong>
  <br><br>
  <sub>Designed & Built with ❤️ by GUY-ATM</sub>
  <br>
  <a href="https://github.com/GUY-ATM">
    <sub>GitHub · GUY-ATM</sub>
  </a>
</p>
