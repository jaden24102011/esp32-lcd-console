# ESP32 LCD 控制台（E32R28T · 纯 C）

基于 ESP32-WROOM-32 + 2.8 寸 ILI9341（240×320）+ XPT2046 电阻触摸的桌面小终端。固件用 **PlatformIO + Arduino 框架 + 纯 C** 编写，浏览器后台由板子自带 HTTP 服务提供，不依赖外网、不用 CDN。

除 `main.cpp`、`lcdspi.cpp`、`sdcard.cpp`、`wifinet.cpp` 四个文件（必须用 Arduino 的 C++ 类）外，其余全部是纯 C。

## 功能

| 功能 | 实现要点 |
|---|---|
| 长文分页阅读 | 正文写入 TF 卡 `/sd/text.txt`，另存分页索引 `text.idx`、校验信息 `text.meta`、断点 `curpage.txt`；翻页只读当前页（≤1KB），不限量、断电不丢 |
| 跑马灯 | 单行滚动，颜色、字号、速度可调 |
| 网页贴图 | 画布切成 240×16 一条（7680 B），Base64 上传，板子解码后推屏 |
| RGB 灯 | 共阳极 PWM：常亮 / 呼吸 / 彩虹 / 闪烁 / 关闭，亮度上限 45% 防屏幕残影 |
| 电脑远程开关机 | 开机走 UDP WOL 魔术包；关机 / 重启 / 锁屏走 PC 端 `pc_agent`（HTTP 8765） |
| 触摸翻页 | PENIRQ 硬件判按下（不用 ADC 阈值）：左半屏上一页、右半屏下一页，长按左退 / 右进 5 页，400ms 冷却 |
| 省电 | 3 分钟调暗、5 分钟待机黑屏、30 分钟深睡；触摸唤醒，唤醒那一下不翻页 |
| 开机动画 | TF 卡上 24 帧 RLE「大肥鱼」，无 PSRAM 也能逐行解码推屏，实测约 12fps / 6.2 秒 |
| WiFi 兜底 | 读 `/littlefs/wifi.json` 连网，失败自动开热点 `ESP32-Setup`；连上后广播 mDNS `jaden_esp32.local`，5 秒查一次掉线重连 |

## 硬件

- 板卡：E32R28T（CYD 系列），ESP32-WROOM-32E，ILI9341 240×320，XPT2046 电阻触摸，MicroSD，USB-C，共阳极 RGB 灯，锂电池
- 屏幕走**硬件 SPI（HSPI，40 MHz）**；触摸、SD 卡各自独立引脚组，互不抢占
- 引脚表见 [`docs/HARDWARE.md`](docs/HARDWARE.md)

## 目录结构

```
.
├── platformio.ini          编译配置（esp32dev + Arduino 框架 + 国内源）
├── src/
│   ├── main.cpp            Arduino 入口，转调 app_setup()/app_loop()
│   ├── app.c               开机初始化、主循环、开机动画、省电状态机
│   ├── config.h            全部硬件事实（引脚 / 尺寸 / 路径 / 阈值）
│   ├── display.c           ILI9341 驱动与文字渲染
│   ├── lcdspi.cpp          C 桥接：把 Arduino SPIClass(HSPI) 暴露给 C
│   ├── pages.c             文字存储、分页索引、跑马灯
│   ├── touchpad.c          XPT2046 触摸与翻页判定
│   ├── httpsrv.c           裸 socket HTTP/1.0 服务器（Basic 认证可选，默认关）
│   ├── api.c               REST 接口 + 路由表
│   ├── wifinet.cpp         WiFi / 热点 / mDNS / 重连
│   ├── sdcard.cpp          TF 卡挂载
│   ├── leds.c              RGB PWM
│   ├── pcpow.c             WOL 与 PC 代理
│   ├── jsonx.c             极简 JSON 取值 + Base64
│   └── font8x8.h           8×8 ASCII 点阵（公有领域）
├── data/                   LittleFS 内容（page.html 网页后台、wifi.json）
├── docs/                   硬件引脚表、接口文档
└── tools/                  接口自测脚本
```

## 快速开始

1. 装 VS Code 扩展 **PlatformIO IDE**，打开本目录
2. 装 **CH340** 串口驱动（设备管理器能看到 COM 口即可）
3. 编译并烧录固件：`pio run -t upload`
4. 烧录 LittleFS（网页后台）：`pio run -t uploadfs`
5. 串口看日志：`pio device monitor`（115200）

### 需要自己准备的三样东西（不在仓库里）

| 文件 | 位置 | 说明 |
|---|---|---|
| `wifi.json` | `data/wifi.json` → 烧进 LittleFS | 照 `data/wifi.example.json` 填 SSID 与密码 |
| `font20.bin` / `punct20.bin` | TF 卡根目录 | 20×20 中文点阵与标点字库，每字 60 字节，码点顺序 0x4E00 起 |
| `secrets.h` | `src/secrets.h` | 抄 `src/secrets.h.example`，填后台账号密码与 PC 代理令牌 |

> 仓库有意不含二进制字库、固件镜像和个人凭据，避免体积膨胀与凭据泄漏。

## 交互

- 左半屏轻点：上一页；右半屏轻点：下一页（以 0xD0 通道读数 1200 / 900 为界）
- 长按 600ms 以上：左边后退 5 页，右边前进 5 页
- 黑屏时摸一下：只唤醒，不翻页；开机头 2 秒不响应触摸

## HTTP 接口

**默认不鉴权**（`config.h` 的 `HTTP_AUTH_ENABLED` 为 0，照着 `auth_check()` 的现成实现即可打开 Basic 认证）。
若要开：把 `HTTP_AUTH_ENABLED` 改成 1，并在 `src/secrets.h` 里填 `AUTH_USER` / `AUTH_PASS`；若打开却忘了填，账号密码会落到 `change-me` 默认值。

接口一览见 [`docs/API.md`](docs/API.md)。自测脚本：

```bash
# 不开认证时
python tools/accept_api.py --host 192.168.1.117
# 开了认证时
python tools/accept_api.py --host 192.168.1.117 --user 你的账号 --password 你的密码
```

## 已知限制

- `pages.c` 无 TF 卡时退回内存模式，最多 64 页、每页上限见 `PAGE_TEXT_MAX`
- 网页贴图是逐条上传，240×320 整屏需要 20 条，WiFi 差时会看到明显扫描线
- `pcpow.c` 的 WOL 依赖电脑主板开启「网络唤醒」，部分主板关机后网卡不供电就唤醒不了
- 触摸是电阻屏，坐标精度有限，因此没有做「点哪翻哪」的任意定位
- 单次上传（贴图 / 字库 / 鱼动画帧）解码后不能超过 7680 字节，超过会返回 `band too big` / `bad base64`

## 与原始工程的差异

本仓库版本在入库前做了一轮整理，主要改动（均不改变对外接口）：

- **显示**：矩形填充、贴图由“每像素 2 次 SPI 调用”改为整行批量推；字形在 `scale=1` 时整字一次上屏；字库查询加单字缓存
- **长文阅读**：`pages.c` 原本每画一个字就 `fopen` + 从文件头数到第 N 字（O(n²)），改为复用文件句柄 + 偏移缓存，同页顺序访问为 O(1)；单元格宽度 16→20 修正
- **接口层**：`api.c` 三处重复的 base64 解析合并、路由改查表；`/api/sdlist` 边界与缓冲区修正
- **安全**：后台账号密码与 `PC_AGENT_TOKEN` 从 `config.h` 移到 `src/secrets.h`（已 gitignore），仓库里只留 `secrets.h.example`
- **网页**：删除未使用函数；`api()` 仅对 GET 重试（避免“关机”类指令被重发）；默认分辨率改为 240×320；文本框上限与固件 `TEXT_MAX` 对齐

## 许可

MIT，见 [LICENSE](LICENSE)。`src/font8x8.h` 来自 [dhepper/font8x8](https://github.com/dhepper/font8x8)（公有领域）。
