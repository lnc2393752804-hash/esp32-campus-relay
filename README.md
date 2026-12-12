# ESP32-S3 校园网中继 + 每日推送

> 一块 ESP32-S3 同时做两件事：把校园网 Portal 认证转成手机可直连的 Wi-Fi 热点，并在每天早晨推送新闻、金句和节日/纪念日提醒到微信。

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![Platform: ESP-IDF](https://img.shields.io/badge/Framework-ESP--IDF-blue.svg)](https://docs.espressif.com/projects/esp-idf/)

---

## ⚠️ 合规与免责声明（务必先读）

本项目通过程序自动完成校园网网页 Portal 登录。在使用前请确认：

- 你所在学校的用户协议是否允许自动化登录、共享网络、多设备 NAT 转发。**若协议禁止，请不要使用本项目。**
- 项目仅用于**个人学习、研究与家庭/宿舍内自用**。作者不对因使用本项目导致的账号封禁、网络中断或违反校规承担任何责任。
- 请**妥善保管自己的账号密码和 SendKey**。`portal_config.h` 含明文凭证，已加入 `.gitignore`，**任何情况下都不要提交到公开仓库**。
- 本项目不含、也不鼓励任何绕过付费或突破网络管控的功能。

---

## 功能特性

### 1. 校园网 Portal 中继
- Station 连接 2.4GHz 开放校园网，模拟 WISPr/AILK Portal 登录流程：
  1. GET 探测 URL → 302 + WISPr XML，取 `<NextURL>`
  2. 跟随 302 到 HTTPS 登录页，解析动态 token / form action
  3. 携带登录页下发的 Cookie POST 表单完成认证
  4. 再次探测确认 204，之后每 60 秒保活，掉线自动重新认证
- SoftAP 供手机连接，AP 侧开启 **NAPT + DNS 转发**，手机可直接上网。
- Wi-Fi 断开或探测失败时，自动 `disconnect + connect` 刷新 DHCP/DNS（不做循环重试，避免把上游打爆）。

### 2. 板载 RGB 状态灯（WS2812/SK6812，GPIO48）

| 状态 | 灯效 |
|---|---|
| 已认证、可上网 | 绿色常亮 |
| 网络断开、正在自动重连 | 橙色快闪（400ms） |
| 认证失败 / DNS 不可达 | 红色慢闪（1.6s） |

> 数据脚默认 GPIO48（ESP32-S3-DevKitC 常见板载脚）。若你的板子不同，改 `firmware/src/led_status.cpp` 顶部的 `LED_GPIO` 宏即可。

### 3. 本地 Web 状态 + 配置页

手机连上热点后访问 `http://192.168.4.1/`，单页包含：

- 中继状态、STA IP、掉线/认证情况
- Server 酱 SendKey、推送开关、金句开关
- 生日/纪念日列表（支持公历与农历），增删
- 「立即测试推送一次」「立即重连校园网」按钮
- 仅允许从 AP 侧（Host 白名单）访问

### 4. 每日推送

- 每天 8 点（可配）后，通过 [Server 酱 Turbo](https://sct.ftqq.com/) 推送到微信：
  - 昨日新闻 + 每日金句（数据源：[60s API](https://60s-api.viki.moe/)）
  - 当天命中的公历/农历节日、生日、纪念日（内置 1900–2100 农历算法，无外部依赖）
- SNTP 对时（阿里云 + pool.ntp.org），当天只推一次，防重复。
- SendKey 与纪念日存设备 NVS，填一次即可，掉电不丢。

---

## 硬件要求

| 项目 | 要求 |
|---|---|
| 主控 | ESP32-S3（推荐 DevKitC-1，板载 RGB 灯与 8MB PSRAM） |
| Flash | 16MB（分区表为 16MB 布局；其他容量需自行调整 `partitions.csv`） |
| 上游网络 | 2.4GHz **开放**校园网（连上后弹网页 Portal 认证） |
| 框架 | ESP-IDF（**不能用 Arduino**：预编译 lwIP 未开启 NAPT） |
| 构建 | PlatformIO 6.x + `espressif32` platform |

> 5GHz 网络不在支持范围（ESP32-S3 仅 2.4GHz）。WPA2-Enterprise / 802.1X 需自行扩展，本项目只覆盖网页 Portal。

---

## 快速开始

### 1. 安装工具

- [PlatformIO Core](https://docs.platformio.org/en/latest/core/installation/index.html)（`pio --version` 可运行即可）
- 也可用 VS Code + PlatformIO IDE 插件

### 2. 获取代码并填写配置

```bash
git clone https://github.com/lnc2393752804-hash/esp32-campus-relay.git
cd esp32-campus-relay/firmware
cp src/portal_config.example.h src/portal_config.h
```

编辑 `src/portal_config.h`，至少填写：

- `CFG_STA_SSID`：校园网 SSID（开放网络，`CFG_STA_PASS` 留空）
- `CFG_AP_SSID` / `CFG_AP_PASS`：自己热点的名称和密码（密码 ≥ 8 位）
- `CFG_CAMPUS_ACCOUNTS[]` / `CFG_CAMPUS_PASSWORD`：校园网账号密码
- `CFG_PORTAL_SSID` / `CFG_PORTAL_ACNAME`：按抓包结果填写（见 `docs/portal-adaptation.md`）

### 3. 编译与烧录

```bash
cd firmware
pio run -e esp32s3_idf
pio run -e esp32s3_idf -t upload
pio device monitor -p COM9 -b 115200     # Windows；Linux/macOS 改成 /dev/ttyUSB0
```

> 端口不写死在配置里，PlatformIO 会自动检测。多板环境可在 `platformio.ini` 里取消注释 `upload_port` / `monitor_port` 手动指定。

⚠️ **首次烧录请烧录完整固件**（bootloader + 分区表 + app）。之后仅改代码时，可以只刷 app 分区以保留 NVS 中的 SendKey 和纪念日：

```bash
python -m esptool --port COM9 --baud 460800 write-flash 0x10000 .pio/build/esp32s3_idf/firmware.bin
```

### 4. 验证

串口应看到类似日志：

```
=== 校园网中继启动 ===
led_status: RMT 初始化完成，GPIO48
Web: http://192.168.4.1/
热点已开启: <你的SSID> (密码已隐藏)
[OK] 校园网已认证，手机可以上网
SNTP 时间同步完成
```

之后手机连上热点：

1. 看板载灯是否为绿色常亮（异常时红闪/橙闪）
2. 浏览器打开 `http://192.168.4.1/` 查看状态
3. 填入 SendKey、添加纪念日 → 点「立即测试推送一次」确认微信收到

---

## 分区表

物理 16MB Flash，`firmware/partitions.csv`：

| 分区 | 偏移 | 大小 | 说明 |
|---|---|---|---|
| nvs | 0x9000 | 20KB | 配置存储（SendKey、纪念日） |
| otadata | 0xE000 | 8KB | OTA 状态 |
| ota_0 | 0x10000 | 4MB | 当前固件 |
| ota_1 | 0x410000 | 4MB | OTA 备用槽（预留） |
| storage | 0x810000 | 7.875MB | 数据区（预留） |
| coredump | 0xFF0000 | 64KB | 崩溃转储 |

> app 分区从默认 1MB 扩到 4MB，是为了给 Web 服务、TLS、农历算法留出余量。改动分区表后**必须整片重刷**，不能只刷 app。

---

## 目录结构

```
esp32-campus-relay/
├── firmware/                  # PlatformIO + ESP-IDF 工程
│   ├── src/
│   │   ├── main.cpp           # Portal 认证状态机 + NAPT 初始化
│   │   ├── portal_config.example.h   # 配置模板（提交）
│   │   ├── portal_config.h           # 真实凭证（本地，已忽略）
│   │   ├── led_status.cpp/.h         # WS2812 状态灯（RMT，无外部依赖）
│   │   ├── web_status.cpp/.h         # Web 状态页 + httpd 实例
│   │   ├── web_config.cpp/.h         # 推送配置 handlers
│   │   ├── daily_push.cpp/.h         # 推送任务
│   │   ├── push_config.cpp/.h        # NVS 配置读写
│   │   └── lunar.cpp/.h              # 农历/节日算法
│   ├── partitions.csv
│   ├── platformio.ini
│   ├── sdkconfig.defaults
│   └── CMakeLists.txt
├── docs/
│   ├── portal-adaptation.md    # 不同学校 Portal 的适配方法
│   └── hardware.md             # 接线与 LED 引脚说明
├── CONTRIBUTING.md
├── SECURITY.md
├── LICENSE
└── .gitignore
```

---

## 常见问题

**Q: 编译报 `sdkconfig` flash size mismatch？**
A: 确认 `sdkconfig.defaults` 里 `CONFIG_ESPTOOLPY_FLASHSIZE_16MB=y` 与 `platformio.ini` 的 `board_upload.flash_size = 16MB` 一致。板型默认是 8MB，必须覆盖。

**Q: 手机连上热点但上不了网？**
A: 先看灯色。红闪=认证失败（查账号/抓包看服务器返回原因）；橙闪=正在重连；绿常亮=应可上网。再确认 `sdkconfig.defaults` 中 `CONFIG_LWIP_IP_FORWARD=y` 与 `CONFIG_LWIP_IPV4_NAPT=y` 均已打开。

**Q: 为什么不用 Arduino 框架？**
A: Arduino-ESP32 预编译的 lwIP 未打开 `IP_NAPT`，没有可链接实现。必须用 ESP-IDF。

**Q: 推送没到微信？**
A: 在 Web 页点「立即测试推送一次」，看串口 `daily_push` 日志。常见原因是 SendKey 填错或过期。

更多适配细节见 [`docs/portal-adaptation.md`](docs/portal-adaptation.md)。

---

## 许可证

[MIT](LICENSE) —— 保留版权声明即可自由使用、修改、分发。再次强调：请遵守所在学校的网络使用规定。
