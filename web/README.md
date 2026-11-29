# web/ —— OneNET 中控台（本机版）

一个纯 Node（零依赖）的小服务：把 OneNET 的 HTTP API 转发给浏览器，并顺手托管这个页面。
**手机连同一个 WiFi 就能打开**，之后想在外网看，再挂一个内网穿透即可。

```
浏览器 ──同源──► server.js ──HTTPS+token──► iot-api.heclouds.com ──► OneNET
                    │
                    └── 托管 index.html / app.js
```

---

## 1. 前置

- Node 18 以上（`node -v` 检查；本项目开发机是 v24）
- OneNET 控制台里已经有：**产品、物模型属性、设备**

## 2. 填配置

只有一个数据文件 `devices.json`（服务参数 + 设备列表）。
仓库里只带模板 `devices.example.json`，第一次用先复制一份：

```powershell
Copy-Item web/devices.example.json web/devices.json
```

`devices.json` 里是真实密钥，已在 `.gitignore` 中，**不要提交**。格式如下：

```json
{
  "server": { "port": 8080, "web_pass": "" },
  "activeId": "dev1",
  "devices": [
    {
      "id": "dev1",
      "name": "客厅音箱",
      "product_id": "你的产品ID",
      "device_name": "你的设备名称",
      "device_key": "设备详情里的鉴权信息（设备密钥）"
    }
  ]
}
```

前两项在：**产品概况** → 产品ID；**设备详情** → 设备名称、鉴权信息。
`web_pass` 先留空（局域网自用不需要）；以后做外网穿透时再填一个口令，访问网址后面加 `?pass=口令`。

> 也可以完全不动这个文件：启动后打开网页「设备」页点「添加设备」即可，
> 服务会自动创建/更新 `devices.json`。

## 3. 启动

前端是 Vue3 + Element Plus（和 `实验报告\...\frontend` 同一个技术栈），分两步：

```powershell
# 第一次：装依赖 + 构建
cd web
npm install
npm run build          # 产物在 web/dist

# 之后：起服务（API + 托管 dist，一个进程）
cd ..
node web/server.js
```

开发阶段想改一行看一行：

```powershell
# 终端 A
node web/server.js                 # API 在 8080
# 终端 B
cd web && npm run dev              # 界面在 5173，/api 自动转发到 8080
```

看到这样就是好了：

```
  OneNET 中控台已启动
  产品ID : xxxxx
  设备名 : device01
  电脑打开: http://localhost:8080
  手机打开: http://192.168.1.23:8080      （需同一 WiFi）
```

## 4. 手机访问（同一 WiFi）

1. 手机连**和电脑同一个** WiFi（不要连访客网络）；
2. 手机浏览器打开上面打印的那个 `http://192.168.x.x:8080`；
3. 打不开，按顺序查：
   - 服务是不是只绑了 `127.0.0.1`（本服务已经绑 `0.0.0.0`，一般不是这个原因）；
   - Windows 防火墙放行 8080（管理员 PowerShell）：
     ```powershell
     netsh advfirewall firewall add rule name="onenet-web" dir=in action=allow protocol=TCP localport=8080
     ```
   - 路由器开了 **AP 隔离 / 访客网络**，设备之间互相不可见。

## 5. 之后要做外网访问

选一个，都是"把本机 8080 暴露出去"，**电脑必须开机**：

```powershell
# A. Cloudflare 快速隧道（免注册，重启换网址）
cloudflared tunnel --url http://localhost:8080

# B. cpolar（国内速度快，注册后）
cpolar http 8080
```

拿到公网网址后，把 `devices.json` 里 `server.web_pass` 设成一句口令，用 `https://xxx/?pass=口令` 访问——
否则任何知道网址的人都能调你的音箱。

## 6. 页面和物模型的对应关系

页面读这些属性（`src/store/device.js` 顶部的 `ID` 表里改）。**枚举类属性在 OneNET 里只能用整数**，
下表的"取值"就是码表：

| 页面元素 | identifier | 类型 | 取值 |
|---|---|---|---|
| 温度 / 湿度 / 信号 | `temperature` / `humidity` / `rssi` | float / float / int | — |
| 当前曲目 / 第几首 / 总数 | `track_name` / `track_index` / `track_total` | string / int / int | — |
| 播放进度 | `track_pos` / `track_dur` | int / int | 秒 |
| 播放状态 | `player_state` | **enum(int)** | 0=空闲 1=播放中 2=暂停 |
| 音量 | `volume`（读写） | int | 0~33 |
| 输出通道 | `output`（读写） | **enum(int)** | 0=扬声器 1=耳机 |
| 上一首/播放/停止/下一首/暂停 | `player_cmd`（读写） | **enum(int)** | 0=无 1=播放 2=停止 3=下一首 4=上一首 5=暂停 |
| 命令去重 | `cmd_seq`（读写） | int | 毫秒时间戳 % 1e9 |
| 命令结果 | `cmd_result` | **enum(int)** | 0=成功 1=参数错误 2=设备忙 3=不支持 4=文件不存在 5=TF卡未挂载 |
| 录音状态 | `rec_state` | **enum(int)** | 0=空闲 1=录音中 2=压缩中 |
| 开始/停止录音 | `record_cmd`（读写） | **enum(int)** | 0=开始 1=停止 |
| 固件版本 | `fw` | string | — |

**如果你控制台里名字不一样**：只改 `src/store/device.js` 顶部的 `ID` 表，下面逻辑不用动。
属性读不到（或超过 90 秒没更新）时页面显示红色「异常」，不会报错。

> ⚠ `record_cmd` 是这次新加的：需要先在 OneNET 物模型里建这个属性（枚举 0/1/2），
> 固件侧也还没处理它（见 `onenet_mqtt.c` 的 `handle_set`）。建好之前点录音按钮会返回"参数错误"。

## 7. 排错

| 现象 | 原因 | 处理 |
|---|---|---|
| 页面一直「离线」、数值都是 `—` | 设备没上报，或属性 identifier 不对 | 控制台「设备调试」看有没有数据；对照 §6 |
| 顶部弹出 `authentication failed ... get device access_key failed` | 产品ID/设备名/密钥 三者有错 | 回控制台核对，注意大小写；密钥要用**设备**的，不是产品的 |
| 弹出 `errno 104xx` / `参数错误` | 属性不在物模型里，或类型不符 | 物模型逐字比对 identifier 和数据类型 |
| 点按钮没反应、提示 `缺少 params` | 前端版本旧（缓存） | Ctrl+F5 强刷 |
| 手机打不开 | 防火墙 / 不同 WiFi / AP 隔离 | 见 §4 |
| 控制台中文乱码 | Windows 控制台代码页是 GBK | 先执行 `chcp 65001` 再启动 |

## 8. 安全

- `devices.json` 里有**所有设备的密钥**，已加进 `.gitignore`，**不要提交、不要截图发群**；
- `server.js` 只从 `dist/` 里取静态文件，`devices.json` 在上一级，越界校验会拦掉，永远不会被当成静态文件发出去；
- 设备页会把密钥显示出来（方便复制），所以这个服务只应跑在可信局域网；
- 外网暴露时必须设 `web_pass`（`devices.json` → `server.web_pass`），并且不要用 8080 这类常见端口直接怼公网。

## 9. 页面与文件

左侧是菜单，点一项右侧整页切换（和 HRMS 那套后台一样）：

| 路由 | 菜单 | 内容 |
|---|---|---|
| `/devices` | 设备 | 多设备列表：切换 / 添加 / 编辑 / 删除 |
| `/workbench` | 工作台 | **只读**：设备状态、信号、固件、播放/录音状态、温湿度 |
| `/mp3` | MP3 播放 | **可操作**：曲目、上一首/播放/暂停/停止/下一首、音量、输出通道 |
| `/record` | 录音 | **可操作**：开始/停止录音、录音状态 |

加一个页面只要两步：`src/views/` 下加 `.vue`，再到 `src/router/index.js` 加一条带 `meta.title` 的路由
（侧栏菜单是自动从路由表生成的，手机底部标签栏也是）。

```
web/
├── devices.json         # 本机数据文件：服务端口/口令 + 设备列表（不要提交）
├── devices.example.json # 上面那个文件的模板（入库）
├── server.js            # OneNET 代理 + 托管 dist/
├── lib/onenet-token.js  # token 算法（server.js 和 tools 共用）
├── index.html           # Vite 入口
├── vite.config.mjs      # 开发代理 /api → 8080；构建输出 dist/
├── package.json         # 依赖：vue / element-plus / vue-router（dev: vite、mqtt）
├── src/
│   ├── main.js
│   ├── App.vue          # 只挂 Layout
│   ├── router/index.js  # 四条路由（菜单由此生成）
│   ├── composables/useIsMobile.js  # 窄屏判断（布局/设备页共用）
│   ├── layout/
│   │   ├── index.vue            # 侧栏 + 顶栏 + router-view；手机换底部标签栏
│   │   └── components/Sidebar.vue / Navbar.vue / BottomNav.vue
│   ├── store/
│   │   ├── device.js    # 轮询 /api/state、取值、新鲜度判断、写属性、多设备
│   │   └── labels.js    # 物模型枚举 → 中文（各页面共用）
│   └── views/
│       ├── DevicesPage.vue # 设备管理
│       ├── Workbench.vue   # 只读信息
│       ├── Mp3Page.vue     # 播放控制
│       └── RecordPage.vue  # 录音控制
├── dist/                # npm run build 产物（已 gitignore）
├── tools/               # 调试用（不影响服务运行）
│   ├── token.js         # 打印 MQTTX / 固件连接参数（零依赖，node 直接跑）
│   └── device-sim.js    # PC 上模拟设备（用 devDependency 里的 mqtt 包）
├── .gitignore
└── README.md
```

---

## 10. 测试步骤（固件还没写也能全链路跑通）

顺序别跳，每步都有明确的"过"的标准。

### 第 1 步：起服务，确认能连上 OneNET

```powershell
node web/server.js
```

浏览器打开 `http://localhost:8080/api/state`：

```json
{"ok":true,"props":{},"times":{},"latest":0}
```

- `ok:true` → **token、产品ID、设备名、密钥全对**，可以往下走；
- `ok:false` + `authentication failed ... access_key not found` → 三个值有一个错（注意设备密钥是**设备**的，不是产品的）；
- 设备还没上报过，`props` 是空的，正常。

### 第 2 步：用 PC 模拟设备连上 OneNET

```powershell
cd web
npm install                     # 只需一次，mqtt 已在 devDependencies 里
node tools/device-sim.js
```

期望输出：

```
✔ 已连接 OneNET（设备名 xxx）
✔ 已订阅下行主题，网页上的操作会出现在这里
→ 上报 (上线)  vol=18 state=0 track=夜曲.mp3
  平台回执: {"code":200,"msg":"success","id":"..."}
```

- 连不上、`Bad username or password` → token 过期或密钥错，重跑 `node token.js` 拿新 token；
- 连上了但回执是 400/参数错误 → 物模型 identifier 或类型不对，见 §6。

同时 OneNET 控制台里：设备状态变 **在线**，物模型页能看到最新数据。

### 第 3 步：看网页

刷新 `http://localhost:8080`（或手机同一 WiFi 打开）：

- 顶部变 **在线**；
- 温度/湿度/信号有数，且每 5 秒跳一次（模拟器在刷新假数据）；
- 曲目显示 `夜曲.mp3 · 3 / 5`。

### 第 4 步：测下行（关键）

在网页上点「下一首」：

- 模拟器窗口出现 `← 下发 [...] {"player_cmd":{"value":3},"cmd_seq":{"value":...}}`；
- 模拟器回 `set_reply`，曲目变成 `七里香.mp3 · 4 / 5`；
- 2 秒内网页跟着变。

顺手测：拖音量滑块、切「耳机」——模拟器都会收到并回执。

### 第 5 步：测离线判定

`Ctrl+C` 停掉模拟器，等 2 分钟，网页顶部应变成 **离线**（`OFFLINE_MS` 是 2 分钟）。

### 也可以不用模拟器

只装 **MQTTX**（图形客户端），连接参数用 `node web/tools/token.js` 打印出来的那几行，
手动往上报主题发一条 JSON 也行——适合只想验证一条报文的时候。

### 常见失败对照

| 现象 | 原因 |
|---|---|
| `/api/state` 返回 `errno:10403` | 产品ID / 设备名 / 密钥 不对 |
| 模拟器 `Bad username or password` | token 过期（1 小时）或密钥错 |
| 模拟器连上但平台无数据 | 上报主题拼错，或 `$sys` 前缀被漏掉 |
| 网页一直离线 | 属性 identifier 和页面 `ID` 表不一致 |
| 网页点按钮，模拟器没反应 | 模拟器没订阅 `property/set`，或设备名被真机占用互踢 |

---

## 11. 搬到别的电脑

前后端**都在 `web/` 里**，但 `dist/` 是构建产物、`node_modules/` 是依赖，两者决定迁移方式：

| 方式 | 要带的东西 | 目标机器上要做 |
|---|---|---|
| **带 dist**（推荐） | `web/` 整个目录，**排除 `node_modules/`** | 装 Node 18+，`node web/server.js` 直接跑 |
| 不带 dist | `web/` 整个目录 | `cd web && npm install && npm run build`，再 `node web/server.js` |

打包命令（在当前目录执行）：

```powershell
robocopy web web_export /E /XD node_modules /XF *.log
Compress-Archive -Path web_export -DestinationPath onenet-web.zip -Force
Remove-Item web_export -Recurse -Force
```

到新机器解压后：

```powershell
node web/server.js            # 端口/口令/设备都在 devices.json 里
```

⚠ 两个注意：

1. **`devices.json` 里有全部设备的密钥**，压缩包等于凭据，别乱发；
2. 固件那边不用迁移——它连的是 OneNET，跟这个网页服务无关。

> 想省事也可以把 `node_modules/` 一起打包（体积大 40MB+，但解压即用）。
