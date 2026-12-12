<p align="center">
  <img src=".github/assets/banner.png" alt="小e：宿舍电量助手，ESP32-S3 固件" width="100%">
</p>

<h1 align="center">🔋 小e · 固件</h1>

<p align="center">
  把宿舍剩余电量做成一颗能摸得到的电池 —— 一块 172×320 的小屏，插上电就自己上网取数<br>
  不显示电量的时候，它是一台小唱片机、一个相框、桌角的一盏氛围灯
</p>

<p align="center">
  <img src="https://img.shields.io/badge/license-GPL--3.0-2ecc71?style=for-the-badge" alt="GPL-3.0">
  <a href="https://github.com/GUY-ATM/Electricity-Firmware/releases"><img src="https://img.shields.io/github/v/release/GUY-ATM/Electricity-Firmware?style=for-the-badge&label=%E7%89%88%E6%9C%AC&color=ff6b81" alt="最新版本"></a>
  <img src="https://img.shields.io/badge/MCU-ESP32--S3-e7352c?style=for-the-badge&logo=espressif" alt="ESP32-S3">
  <img src="https://img.shields.io/badge/Arduino--ESP32-3.3.12-00979d?style=for-the-badge&logo=arduino" alt="Arduino-ESP32">
  <img src="https://img.shields.io/badge/LVGL-9.5-2f7fd8?style=for-the-badge" alt="LVGL 9.5">
</p>

<p align="center">
  <a href="https://github.com/GUY-ATM/Electricity-App"><img src="https://img.shields.io/badge/%F0%9F%93%B1%20%E9%85%8D%E5%A5%97%20App-Electricity--App-4285f4?style=for-the-badge" alt="配套 App"></a>
  <a href="https://github.com/GUY-ATM/PhoneMusicController"><img src="https://img.shields.io/badge/%F0%9F%96%A5%20%E7%94%B5%E8%84%91%E7%AB%AF-PhoneMusicController-7c5cff?style=for-the-badge" alt="电脑端"></a>
</p>

> 这是**设备端固件**：真正去宿舍电量接口取数的是这块摆件（江夏版自己连 Wi-Fi、按周期请求），
> 手机 [Electricity-App](https://github.com/GUY-ATM/Electricity-App) 和电脑端
> [PhoneMusicController](https://github.com/GUY-ATM/PhoneMusicController) 只是通过低功耗蓝牙读它、写它、把指令经它转发回手机。
> 三端的协议契约与 [`src/ble_bridge.h`](src/ble_bridge.h)、[`src/media_relay.h`](src/media_relay.h) 一一对应，改协议必须三端同时改。

## ✨ 做了什么

| | 说明 |
|---|---|
| 🔋 **电池液面** | 竖屏 172×320，空电遮罩自上而下压，304 px 是满量程：剩余多少度一眼可见。液面颜色是全局唯一色源，App 下发后整块屏跟着变；贴合风格有 `shell` / `gap` 两套，都只摆两张图的位置，不改动画 |
| 🌐 **自己上网取数** | 江夏版开机取一次电量就关 WiFi。Wi-Fi 名称与密码由 App 通过蓝牙写进 NVS，取不到就留空液柱 —— 空液柱表示「暂无读数」，不是 0% |
| 🖼️ **静态与动态屏保** | 图片与动图打成 WPAK 包分片上传，落进 9.9 MB 独立分区；支持横屏构图（编码时转 90° 烘进竖屏缓冲），传完即放，掉电不丢 |
| 🎵 **媒体中继** | 手机放歌 → 封面 140×140 JPEG、4bpp 文字位图、播放进度一起推到屏上；媒体页横屏 320×172：转盘 + 唱臂 + 歌词 + 进度条。按键切歌和电脑端遥控都从这里转回手机执行 |
| 💡 **氛围灯** | 底部 6 颗 WS2812B 跟着封面取色流动，亮度限幅 + 120 mA 电流预算，不是把整颗灯珠开到爆 |
| ⌨️ **两个按键就够** | GPIO1 平时切电池页 / 屏保、放歌时切下一曲；GPIO2 全页面熄屏，背光按曲线淡出而不是硬断 |
| 🧩 **一份源码两个版本** | 江夏版联网取宿舍电量，社区版不联网、改用板载电池，靠 `FW_EDITION` 一个宏分叉，App 不用装两个 |

## 🧩 它是怎么连起来的

```text
┌──────────────────┐    WiFi / HTTPS     ┌────────────────────┐    BLE GATT     ┌──────────────────┐
│ 宿舍电量接口      │ ◄────────────────── │ 小e · ESP32-S3      │ ◄─────────────► │ 手机 App          │
│（第三方平台）     │    开机 / 按周期取数  │ 172×320 屏 + 氛围灯  │  data / cmd     │ Electricity-App   │
└──────────────────┘                     │ 封面·歌词·进度缓存   │  ack / 壁纸      └──────────────────┘
                                         └────────────────────┘
                                                   ▲
                                                   │ 媒体中继 FFF0（下行控制、上行状态）
                                         ┌────────────────────┐
                                         │ 电脑端              │
                                         │ PhoneMusicController│
                                         └────────────────────┘
```

- 一帧 `data` 带 `kwh / percent / days / bright / poll / color / cal / bld / flr / room / vbat / disp`，
  App 全靠它回显控件；一帧 `ack` 回硬件真正生效的值，还带「只写进 NVS、屏上还没变」的 `pending` 标记。
- **接口地址、学校编号、容量上限都是固件侧的常量**，App 不知道也不需要知道 —— 它只负责「楼栋 / 楼层 / 门牌」这三个数。

## 🖥️ 屏幕上的四页

| 页 | 里面有什么 |
|---|---|
| 🔋 **电池** | 液柱 + 剩余度数 + 预计可用天数；上电直接落位，之后的变化才走动画 |
| 🖼️ **屏保** | 静态图或动图，GPIO1 切换；没传过可用的壁纸，按了也不会切 |
| 🎵 **媒体** | 横屏转盘 + 唱臂 + 歌词 + 进度条；手机有播放内容才自动进来，`0x83` 或断链 4 秒自动退回 |
| ⬛ **黑屏** | GPIO2 熄屏，背光 600 ms 内越暗越快；亮屏先把画面画完再起背光（约 620 ms），不会看见画了一半的屏 |

## 🧠 一份源码，两个版本

在 [`firmware_config.h`](firmware_config.h) 里改 `FW_EDITION` 后重新编译，其余源码一字不改：

| 版本 | `FW_EDITION` | 标识 | 液柱显示的是 |
|---|:---:|:---:|---|
| 江夏版（默认） | `1` | `ed=jx` | 福建江夏学院宿舍剩余用电量（kWh），需 App 下发 Wi-Fi 与查询房间 |
| 社区版 | `0` | `ed=sq` | 设备自身的电池百分比（80 × 电压百分比），不连 Wi-Fi、不用配房间 |

连上后固件先发一帧 `{"type":"hello","ed":"jx"|"sq"}`（并补发 4 次），App 据此切换整套界面；社区版的大数字显示的是**当前电压**，ESP32 页里的房间 / 频率 / 容量三张卡会整体隐藏。

## 🔧 硬件

| 物料 | 型号 | 说明 |
|---|---|---|
| 主控 | ESP32-S3-WROOM-1-N16R8 | 16 MB Flash + 8 MB OPI PSRAM，**16 MB 是硬性要求**（动画壁纸分区就占 9.9 MB） |
| 屏幕 | 1.47″ ST7789 · 172×320 | RGB565、竖屏，SPI 接线见 `User_Setup.h` |
| 背光 | GPIO47 | LEDC 20 kHz / 8 bit，0–100% 可调 |
| 按键 | GPIO1 / GPIO2 | 另一端接地，内部上拉，按下为低，20 ms 消抖 |
| 电池采样 | GPIO5（ADC1） | 10 k / 15 k 分压，满电 4.2 V 落到引脚约 1.68 V |
| 氛围灯 | GPIO7 | 6 颗 XL-3528RGBW-2812B 串接，走 RMT 硬件时序 |
| 电池 | YC602535-S · 600 mAh | 3.7 V 聚合物，空闲关 WiFi 省电 |

> 采样脚之所以选 GPIO5：ADC2 在 WiFi 常开时不可用，只有 ADC1 能两头兼顾。

## 🚀 第一次点亮（江夏版）

1. 空白设备烧录后首次启动，显示**空液柱**。这是「还没读到数」，不是没电。
2. 打开「小e」App 连上设备，在 **ESP32 设置** 里分别下发 **Wi-Fi 网络**和**查询房间**，先后顺序不限。请用 2.4 GHz。
3. 两项齐全后设备才联网查询，读到有效值液柱自动浮起来。配置存在设备上，普通重启不用重填。
4. App 两分钟不发指令，设备把 WiFi 关掉省电 —— 屏上仍是上次读到的数字，蓝牙照样能连。

固件不内置 Wi-Fi 名称、密码或房间号；仓库里也不含任何真实房间数据。

## 🛠️ 编译与烧录

- **不想自己编**：[Releases](https://github.com/GUY-ATM/Electricity-Firmware/releases/latest) 里有 16 MB 整包固件 —— `jx.bin` 是江夏版、`nojx.bin` 是社区版，烧录工具里地址填 `0x0` 直接刷。
- **环境**：Arduino IDE 2.x + Arduino-ESP32 **3.3.12**（4.x 的 HAL 与编译参数改动很大，TFT_eSPI 和 LVGL 的适配层容易直接编不过，或者编过了跑起来花屏）。
- **依赖库**：LVGL `9.x`、TFT_eSPI、ArduinoJson、TJpg_Decoder。

| 设置项 | 取值 |
|---|---|
| Board | `ESP32S3 Dev Module` |
| Flash Size | `16MB (128Mb)` |
| Partition Scheme | `Huge APP (3MB No OTA/1MB SPIFFS)`，或用仓库的 [`partitions.csv`](partitions.csv) |
| PSRAM | `OPI PSRAM` |
| Flash Mode / Upload Speed | `QIO 80MHz` / `115200` |

烧录前只有三个文件要动：

1. [`lv_conf.h`](lv_conf.h) —— 仓库里已经带好（LVGL 9.5、色深 16、172×320），确保 IDE 加载的是这一份。
2. `User_Setup.h`（TFT_eSPI）—— 选 ST7789、宽高 172×320、按实际接线填 SPI 引脚，**并把 `TFT_BL` 注释掉**：背光归固件的 LEDC 管。
3. [`firmware_config.h`](firmware_config.h) —— `FW_EDITION` 选版本；整包固件发布时可直接用烧录工具从 `0x0` 刷入。

## 🔧 换一所学校要改什么

取数这块是单独写的，接口当成外部黑盒，适配另一所学校只涉及下面几处：

| 位置 | 常量 / 函数 | 作用 |
|---|---|---|
| [`src/battery_data.cpp`](src/battery_data.cpp) | `kQueryUrl`、`kQueryHost`、`kQueryProductIds`、`kQuerySchool`、`kQueryBusiness`、`kQueryMethod` | 接口地址与固定参数，按字节异或存储（`decode_query_text()` 解密），源码里不出现明文 |
| [`src/battery_data.cpp`](src/battery_data.cpp) | `map_building()` | 楼栋号映射（江夏是 1–13 号楼 +27，其余原样） |
| [`src/battery_data.cpp`](src/battery_data.cpp) | `build_roomverify()` | `roomverify` 串格式：`1-<楼栋>--<楼层>-<房间>` |
| [`firmware_config.h`](firmware_config.h) | `BATTERY_CAPACITY_KWH` | 宿舍满电容量，默认 80 度，运行时可被 App 调到 20–500 |

App 侧要同步同样的楼栋映射，否则两端会各算一遍。

## ⌨️ 两个按键

| 场景 | GPIO1（切页面 / 切歌） | GPIO2（熄屏） |
|---|---|---|
| 电池界面 | 切到屏保（没壁纸则无反应） | 熄屏 / 亮屏 |
| 屏保 | 回到电池界面，屏保不再固定 | 熄屏 / 亮屏 |
| 媒体页 | 下一曲（指令发给手机，屏跟着换） | 熄屏 / 亮屏 |
| 黑屏状态 | 切换成功会顺带亮屏（约 100 ms） | 取消这次亮屏，保持全黑 |

## 📡 蓝牙协议

| 服务 | UUID | 特征 |
|---|---|---|
| 电量 / 设置 | `0xB470` | data `0xB471`（notify）、cmd `0xB472`（write）、ack `0xB473`（notify）、壁纸 `0xB474` + 进度 `0xB475` |
| 媒体中继 | `0xFFF0` | cmd `0xFFF1`、event `0xFFF2`、report `0xFFF3`、state `0xFFF4` |

广播名 `XiaoE`，MTU 取 247。媒体状态帧是纯 JSON（首字节 `{`），上行 `0x80` 状态 / `0x81` 封面 / `0x82` 文字，下行 `0x01~0x08` 控制、`0x10` 请求状态、`0x11` 重发封面、`0x12` 能力位、`0x83` 停中继。

## 📚 源码结构

| 路径 | 用途 |
|---|---|
| [`battery_ino.ino`](battery_ino.ino) | 入口：初始化顺序、LVGL 刷屏、主循环调度 |
| [`firmware_config.h`](firmware_config.h) | 版本开关与全部编译期默认值 |
| [`lv_conf.h`](lv_conf.h) / [`partitions.csv`](partitions.csv) | LVGL 9.5 配置 / 16 MB 分区（`anim` 从 `0x610000` 起） |
| [`src/battery_data.cpp`](src/battery_data.cpp) | WiFi 取数、开机节流、休眠与 NVS 缓存 |
| [`src/ble_bridge.cpp`](src/ble_bridge.cpp) | BLE 服务、cmd 解析、data / ack 投递 |
| [`src/media_relay.cpp`](src/media_relay.cpp) | 媒体中继：状态、封面、文字、握手与转发 |
| [`src/media_view.cpp`](src/media_view.cpp) | 媒体页渲染：转盘、唱臂、歌词、增量进度条 |
| [`src/media_store.cpp`](src/media_store.cpp) | 壁纸分区：WPAK 头、分片接收、读取 |
| [`src/display_mode.cpp`](src/display_mode.cpp) | 电池 / 屏保 / 媒体四态切换与进出动画 |
| [`src/ui_theme.cpp`](src/ui_theme.cpp) | 配色 + 校准（sRGB → RGB565 的 gamma / 白平衡） |
| [`src/ambient_light.cpp`](src/ambient_light.cpp) / [`src/backlight.cpp`](src/backlight.cpp) | 氛围灯取色 / 背光渐变 |
| [`src/ui/`](src/ui/) | BEKEN LVGL Designer 生成的页面代码与回调 |

## ⚠️ 踩过的坑

- **背光必须绕过 TFT_eSPI**：`User_Setup.h` 里留着 `TFT_BL` 会和 LEDC 抢同一个脚，App 调亮度直接失效，上电还会残留半张旧画面。
- **PSRAM 必须 OPI**：N16R8 的 R8 是八线；选 QSPI 或 Disabled，媒体页会空白甚至直接重启。
- **一帧 data 的硬上限是 244 字节**（MTU 247 − 3）。加字段超过它，ESP32 是**整条 notify 不发**，串口还照打「已发送」，App 一个字段都收不到 —— 看着就像「连不上设备」。所以 `fit` 这类字段用单字符 `s` / `g`，长字符串一律缩写。
- **126 KB 媒体常驻缓冲必须在 `battery_data_init()` 之前预留**，否则 mbedTLS 握手会失败。
- **背光脚复位时是上拉**，固件在 `initVariant()` 里先把它拉低，才没有上电闪屏。
- 固件能跑的前提是板包 3.3.12 —— 遇到玄学问题先回到这个版本复现。

## 🤝 贡献

欢迎 Issue 与 Pull Request。改协议请三端一起改（固件 / App / 电脑端），并附上实物验证的截图或串口日志。

## 📄 License

**GPL-3.0**，与配套 App 保持一致。

`src/ui/**` 的页面代码由 BEKEN LVGL Designer 生成，文件头保留了 BekenCorp 的版权声明，分发时请一并保留。

<p align="center"><em>先看好电，再放首歌。</em></p>
