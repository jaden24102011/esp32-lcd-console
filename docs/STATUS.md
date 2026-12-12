# 仓库状态

本仓库是逐步上线的，当前进度：

| 部分 | 状态 |
|---|---|
| README、引脚表、接口文档、许可证、忽略规则 | ✅ 已入库 |
| `src/config.h`、`main.cpp`、`app.h`、`lcdspi.cpp`、`sdcard.cpp`、`wifinet.cpp`、各模块头文件 | ✅ 已入库 |
| `src/app.c`（主循环与开机动画） | ⏳ 待推 |
| `src/display.c`、`pages.c`、`touchpad.c` | ⏳ 待推 |
| `src/api.c`、`httpsrv.c`、`jsonx.c`、`leds.c`、`pcpow.c`、`font8x8.h` | ⏳ 待推 |
| `data/page.html`（网页后台，约 52 KB） | ⏳ 待推 |

所以在补齐之前，仓库不能直接 `pio run` 编译 —— 缺的是上表“待推”那几个文件。
补齐后这份状态表会删掉。
