# HTTP 接口

板子内置 HTTP/1.0 服务器（端口 80），**全部请求需 HTTP Basic 认证**（账号密码在 `src/secrets.h`，缺省 `admin` / `change-me`）。响应统一 `Content-Type: application/json`，字段 `ok=1` 表示成功。

## 页面

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/` | 返回 LittleFS 里的 `page.html` 后台页面 |
| GET | `/favicon.ico` | 固定 204，避免浏览器反复 404 |

## 状态

| 方法 | 路径 | 参数 | 返回 |
|---|---|---|---|
| GET | `/api/status` | — | `ok,w,h,currentPage,totalPages,ip,up,mem,penirq,touchX,touchY` |
| GET | `/api/touch` | — | `ok,penirq,x,y`（0.2 秒轮询，触摸调试面板用） |
| GET | `/api/sdlist` | — | `ok,files:[{n,s}]`，列 TF 卡根目录与文件大小 |

## 显示

| 方法 | 路径 | 参数（JSON） | 说明 |
|---|---|---|---|
| POST | `/api/image` | `w,h,y0,bh,data` | 贴一条横向切片，`data` 为 RGB565 大端 Base64；整屏 240×320 需 20 条（`bh=16`） |
| POST | `/api/text` | `text,color,size,scroll,speed,append` | 发文字。`color` 形如 `#ff3060`，`size` 像素字号，`scroll=1` 走跑马灯，`append=1` 追加到已有正文（分块发超长文本用） |
| POST | `/api/page/prev` | — | 上一页 |
| POST | `/api/page/next` | — | 下一页 |
| POST | `/api/page/goto` | `page` | 跳到指定页（0 起） |
| POST | `/api/clear` | — | 清屏并清除文字 |

## 资源上传

| 方法 | 路径 | 参数（JSON） | 说明 |
|---|---|---|---|
| POST | `/api/font` | `off,data,punct` | 分块上传字库，`off` 为字节偏移，`punct=1` 写标点库；对应 `/sd/font20.bin`、`/sd/punct20.bin` |
| POST | `/api/fish` | `frame` \| `name`, `off`, `data` | 分块上传开机动画：`name` 取 `rle` / `pal` / `off` 分别写 `fish_rle.bin` / `palette565.bin` / `frame_off.bin`，否则按 `frame` 写 `v01.raw`… |
| POST | `/api/load` | `path` | 读 TF 卡上任意 txt（如 `/sd/jianai.txt`），换书并重建索引 |

## 外设与服务

| 方法 | 路径 | 参数（JSON） | 说明 |
|---|---|---|---|
| POST | `/api/rgb` | `r,g,b,bright,mode` | `mode` 取 `static` / `breath` / `rainbow` / `blink` / `off` |
| POST | `/api/wol` | `mac,broadcast` | 发 WOL 魔术包开机，`mac` 形如 `90:2B:34:54:8A:C7` |
| POST | `/api/pc` | `ip,port,action` | 请求 PC 端代理，`action` 取 `shutdown` / `reboot` / `lock` / `cancel`，默认端口 8765 |
| GET/POST | `/api/touchdebug` | — | GET 读 5 点校验结果，POST 开始新一轮点位调试 |
| POST | `/api/reset` | — | 重启板子 |

## 示例

```bash
# 查状态
curl -u admin:change-me http://192.168.1.117/api/status

# 发一段红字
curl -u admin:change-me -X POST http://192.168.1.117/api/text \
     -d '{"text":"你好，板子","color":"#ff3060","size":24,"scroll":0}'

# 下一页
curl -u admin:change-me -X POST http://192.168.1.117/api/page/next
```

## 错误约定

- `401`：未带或少带认证信息
- `404`：路径不存在
- `{"ok":0,"msg":"..."}`：参数错误，`msg` 说明原因（如 `bad args` / `no sd` / `bad base64`）
