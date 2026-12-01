# XIAO ESP32S3 LED/BOOT/ST7789 时钟（ESP-IDF v6.1）

精简版固件：板载 LED 闪烁、BOOT 键深度睡眠开关机，以及 1.69 寸 ST7789 LCD 上的一屏时钟界面。
烧录完成后上电即显示日期、星期、时分秒、时区与实时天气。

## 功能

- 上电后板载 LED 以 1 Hz 闪烁
- LCD 显示时钟：`HH:MM:SS`（大号字）、`YYYY-MM-DD 星期X`、时区标签、天气现象 + 温度、湿度、天气更新时间、WiFi/IP 状态
- 时间来源：
  - 已配置 WiFi 且联网成功时，通过 SNTP（`ntp.aliyun.com` / `cn.pool.ntp.org` / `pool.ntp.org`）自动授时，时区由 `CONFIG_APP_TZ`（POSIX TZ 字符串）决定
  - 未联网时用编译时间兜底，界面右上角时区行显示 `RTC`
- 天气来源：默认走中国天气网数据（`http://t.weather.itboy.net`，明文 HTTP、无需 API Key、国内可达），城市用城市编码指定（重庆 `101040100`），每 20 分钟刷新一次；也可在 menuconfig 切到 Open-Meteo（HTTPS，境外域名，国内手机网络常超时）
- 短按 BOOT 键进入深度睡眠（LED 和 LCD 背光关闭，WiFi 停止）
- 再按 BOOT 键从深度睡眠唤醒，恢复 LED 闪烁和时钟显示

## 硬件

| 外设 | 说明 |
|---|---|
| 主控 | Seeed Studio XIAO ESP32S3（ESP32-S3R8，8 MB Flash，8 MB OPI PSRAM） |
| 用户 LED | GPIO21，橙色，低电平点亮 |
| BOOT 键 | GPIO0，低电平按下，RTC GPIO，用作 EXT0 唤醒源 |
| LCD | 金逸晨 1.69 寸 TFT，ST7789V2，240×280，SPI，10pin 带字库版本 |

### LCD 接线

10pin 屏幕请按丝印名称接线，不要按物理顺序猜。

| LCD 引脚 | XIAO 引脚 | ESP32-S3 GPIO |
|---|---|---|
| VCC | 3V3 | — |
| GND | GND | — |
| SCL / CLK | D8 | GPIO7 |
| SDA / DIN / MOSI | D10 | GPIO9 |
| CS | D6 | GPIO43 |
| DC / D/C | D7 | GPIO44 |
| RES / RST | D0 | GPIO1 |
| BLK / LED | D1 | GPIO2 |

10pin 带字库版本多出来的字库脚（常见标注 `F_CS`、`FONT_CS`、`CS1`、`NC` 或第二个 `GND`）当前不使用，可悬空；如果是第二个 `GND`，接到 GND。

LCD 参数在 `main/lcd_st7789.c` 顶部：

- SPI Mode 3，20 MHz
- Y 偏移 20，颜色反转，BGR
- 240×280 RGB565 全帧缓冲放在 PSRAM，绘制完成后整帧刷新

## 时钟配置

配置项位于 `main/Kconfig.projbuild`，可直接改 `sdkconfig.defaults`，也可以运行：

```powershell
.\build.ps1 menuconfig
# Clock demo -> 配置 SSID / 密码 / 时区 / 经纬度
```

| 配置项 | 默认值 | 说明 |
|---|---|---|
| `CONFIG_APP_WIFI_SSID` | `pura80` | 2.4 GHz WiFi 名称，留空则完全离线（仅 RTC 时间） |
| `CONFIG_APP_WIFI_PASSWORD` | `88888888` | WiFi 密码，开放网络留空 |
| `CONFIG_APP_TZ` | `CST-8` | POSIX 时区字符串，如 `JST-9`、`EST5EDT`、`CET-1CEST,M3.5.0,M10.5.0/3` |
| `CONFIG_APP_TZ_LABEL` | `UTC+08:00` | 屏幕上显示的时区标签（ASCII） |
| `CONFIG_APP_WEATHER_SOURCE_CN` | 选中 | 中国天气网（HTTP，国内可达，无需 Key） |
| `CONFIG_APP_WEATHER_CITY_ID` | `101040100` | 城市编码：重庆 `101040100`、北京 `101010100`、上海 `101020100`、广州 `101280101` |
| `CONFIG_APP_LATITUDE` | `29.5630` | 仅 Open-Meteo 源使用 |
| `CONFIG_APP_LONGITUDE` | `106.5516` | 仅 Open-Meteo 源使用 |
| `CONFIG_APP_WEATHER_PERIOD_MIN` | `20` | 天气刷新周期（分钟） |

改完 `sdkconfig.defaults` 后需删除已有的 `sdkconfig` 才会重新生效（首次编译会自动生成），然后重新编译并烧录：

```powershell
Remove-Item sdkconfig
.\build.ps1 build
.\build.ps1 factory
flash.bat COM3
```

注意：

- WiFi 名称/密码是编译期配置，改完必须重新编译烧录，烧录后运行期不能修改
- `CONFIG_APP_WIFI_SSID` 为空时，WiFi/HTTP/TLS 代码不会链接进固件（体积约 330 KB，比联网版本小 700 KB 左右），屏幕底部显示 `NO WIFI CONFIG`，时间来自 RTC 兜底
- 带联网功能时固件约 1.0 MB，因此 `CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE` 把 app 分区放大到 1500 KB
- 默认天气接口是 `t.weather.itboy.net`（中国天气网数据镜像，明文 HTTP），请求失败每 30 秒重试；NTP 使用 `ntp.aliyun.com` 等国内可达服务器
- 若该镜像失效，可在 menuconfig 切到 `CONFIG_APP_WEATHER_SOURCE_OPEN_METEO`（需要设备能访问 `api.open-meteo.com`）
- 用手机热点（如 `pura80`）时必须把热点频段设成 **2.4 GHz**：鸿蒙/安卓的"个人热点 → 更多共享设置 → AP 频段"，ESP32-S3 没有 5 GHz 射频，选 5 GHz 会一直停在 `WIFI ...`
- 手机热点在无设备连接时会自动关闭，调试期间请保持热点常开；固件已设置 `WIFI_PS_NONE`，避免省电休眠被热点踢掉
- SSID 与密码以明文写在 `sdkconfig.defaults` 中，若要避免入库可改填本地 `sdkconfig`（该文件不入版本管理）

## 字体

界面文字使用 2bpp（4 级灰度）点阵字库，数据由 `tools/gen_font.ps1` 用 Windows 自带字体渲染生成到 `main/font_data.h`：

- 大号数字 28×34，Segoe UI Bold 36pt（`HH:MM:SS`）
- 中号 20×23，Segoe UI 24pt（温度）
- ASCII 12×19，Consolas 14pt，单色硬边（标签、时区、状态）
- 中文 18×17，黑体 13.5pt（星期与天气现象，共 36 字）

需要增删字符时修改脚本里的字形集合后重新运行：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\gen_font.ps1
```

## 目录结构

```text
.
├── main/
│   ├── CMakeLists.txt
│   ├── Kconfig.projbuild    # WiFi / 时区 / 经纬度 / 刷新周期配置
│   ├── main.c               # LED 闪烁 + BOOT 深度睡眠 + 启动顺序
│   ├── lcd_st7789.h/.c      # ST7789 驱动 + 全帧缓冲绘制原语
│   ├── clock_ui.h/.c        # 时钟界面排版与每秒刷新任务
│   ├── net_clock.h/.c       # WiFi STA + SNTP 授时 + Open-Meteo 天气
│   ├── font_data.h          # 由 tools/gen_font.ps1 生成的点阵字库
│   └── halloween_images.h   # 旧的万圣节图标数据（当前不再使用）
├── tools/gen_font.ps1       # 点阵字库生成脚本
├── build.ps1                # 本机 ESP-IDF 构建脚本
├── flash.bat                # 使用 firmware.factory.bin 烧录
├── firmware.factory.bin     # 一体式固件（0x0 起烧录）
└── sdkconfig.defaults       # 默认配置
```

## 编译与烧录

本机 ESP-IDF 路径写在 `build.ps1` 中，当前为：

```powershell
$env:IDF_PATH = "D:\esp-idf\v6.1\esp-idf"
```

首次使用或切换芯片时：

```powershell
.\build.ps1 set-target
```

编译：

```powershell
.\build.ps1 build
```

生成 `firmware.factory.bin`（`flash.bat` 使用）：

```powershell
.\build.ps1 factory
```

烧录：

```bat
flash.bat COM3
```

或：

```powershell
.\build.ps1 fullflash -Port COM3
```

串口监视：

```powershell
.\build.ps1 monitor -Port COM3
```
