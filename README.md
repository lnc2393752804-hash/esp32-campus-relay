# ESP32-S3 校园网 Portal 中继

> 一块 ESP32-S3 把校园网网页 Portal 认证转成手机可直连的 2.4GHz Wi-Fi 热点，带板载状态灯、本地状态页与实时网速曲线。

[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)
[![Platform: ESP-IDF](https://img.shields.io/badge/Framework-ESP--IDF-blue.svg)](https://docs.espressif.com/projects/esp-idf/)

---

## ⚠️ 合规与免责声明（务必先读）

本项目通过程序自动完成校园网网页 Portal 登录。在使用前请确认：

- 你所在学校的用户协议是否允许自动化登录、共享网络、多设备 NAT 转发。**若协议禁止，请不要使用本项目。**
- 项目仅用于**个人学习、研究与宿舍内自用**，不含也不鼓励任何绕过付费或突破网络管控的功能。
- `portal_config.h` 含明文账号密码，已加入 `.gitignore`，**任何情况下都不要提交到公开仓库**。
- 作者不对因使用本项目导致的账号封禁、网络中断或违反校规承担任何责任。

---

## 功能特性

### 1. 校园网 Portal 中继
- Station 连接 2.4GHz 开放校园网，模拟 WISPr/AILK Portal 登录：探测 302 → 取 `<NextURL>` → 跟随到 HTTPS 登录页解析表单 → 携带 Cookie POST → 再次探测确认 204。
- SoftAP 供手机连接，AP 侧开启 **NAPT + DNS 转发**；上游 DHCP 未下发有效 DNS 时自动回退 `114.114.114.114`。
- 三态探测（已认证 / 需认证 / 网络故障）：网络故障保持连接不误判；仅 Portal 明确拒绝连续 3 次才重连刷新会话。
- **定期强制重认证**：默认每 12 小时（`CFG_FORCE_REAUTH_INTERVAL_MS`）轮换一次 STA MAC 并重新走完整 Portal POST 登录，避免长期复用同一会话出现限速/劣化；若换 MAC 后探测仍返回 204（命中旧会话）会自动再轮换，最多 4 次。MAC 轮换序号存 NVS，重启后连续递增。

### 2. 板载 RGB 状态灯（WS2812/SK6812，GPIO48）

| 状态 | 灯效 |
|---|---|
| 已认证、可上网 | 绿色常亮 |
| 网络断开、正在自动重连/重认证 | 橙色快闪（400ms） |
| 认证失败 / DNS 不可达 | 红色慢闪（1.6s） |

### 3. 本地 Web 状态页

手机连上热点后访问 `http://192.168.4.1/`：

- 中继状态、STA IP、已连手机数、认证状态、运行时长、空闲内存
- 实时网速：当前上下行速率 + 最近 60 秒折线图，每 2 秒自动刷新
- 「立即重连校园网」按钮
- 仅接受 AP 网关 Host（`192.168.4.1`）访问，`/api/speed` 同样限制

### 4. 实时网速监控
- 基于 ESP-IDF 原生 `IP_EVENT_TX_RX` 统计 STA 网卡收发字节，独立任务每秒采样，不 hook lwIP 内部函数。
- 串口每 15 秒打印累计流量、瞬时速率与空闲内存，便于诊断。

### 5. 吞吐调优（`sdkconfig.defaults`）
- CPU 240MHz；Wi-Fi / lwIP 热点路径放 IRAM（`ESP_WIFI_EXTRA_IRAM_OPT`、`LWIP_IRAM_OPTIMIZATION`）。
- AMPDU BA 窗口 16、静态 RX buffer 16、动态 RX/TX buffer 48。
- `TCPIP_RECVMBOX_SIZE=64`、TCP 窗口 32768、`TCPIP_TASK_STACK_SIZE=6144`（曾因栈不足崩溃，栈不可减小）。
- 运行期 `esp_wifi_set_ps(WIFI_PS_NONE)` 关闭 Modem 省电。

---

## 硬件要求

| 项目 | 要求 |
|---|---|
| 主控 | ESP32-S3（推荐 DevKitC-1） |
| Flash | 16MB（按 16MB 分区表；其他容量需改 `partitions.csv`） |
| 上游网络 | 2.4GHz **开放**校园网（连上后弹网页 Portal 认证） |
| 框架 | ESP-IDF（不能用 Arduino：预编译 lwIP 未开启 NAPT） |
| 构建 | PlatformIO + `espressif32` platform |

---

## 快速开始

```bash
git clone https://github.com/lnc2393752804-hash/esp32-campus-relay.git
cd esp32-campus-relay/firmware
cp src/portal_config.example.h src/portal_config.h   # 填写 SSID/热点/账号/Portal 字段
pio run -e esp32s3_idf
pio run -e esp32s3_idf -t upload
pio device monitor -b 115200
```

- 串口默认 115200；多板环境请在 `platformio.ini` 取消注释并指定 `upload_port` / `monitor_port`。
- 首次烧录烧完整固件；之后仅改代码可只刷 app 分区（保留 NVS）：
  `python -m esptool --port <PORT> --baud 460800 write-flash 0x10000 .pio/build/esp32s3_idf/firmware.bin`
- 串口看到 `[OK] 校园网已认证，手机可以上网` 后，手机连热点、访问 `http://192.168.4.1/` 即可。

---

## 分区表（16MB）

| 分区 | 偏移 | 大小 | 说明 |
|---|---|---|---|
| nvs | 0x9000 | 20KB | MAC 轮换序号等运行配置 |
| otadata | 0xE000 | 8KB | OTA 状态 |
| ota_0 | 0x10000 | 4MB | 当前固件 |
| ota_1 | 0x410000 | 4MB | 备用槽（预留） |
| storage | 0x810000 | 7.875MB | 数据区（预留） |
| coredump | 0xFF0000 | 64KB | 崩溃转储 |

---

## 目录结构

```
esp32-campus-relay/
├── firmware/
│   ├── src/
│   │   ├── main.cpp                 # Portal 状态机 + NAPT + MAC 轮换/定期重认证
│   │   ├── portal_config.example.h  # 配置模板（提交）
│   │   ├── led_status.cpp/.h        # WS2812 状态灯（RMT）
│   │   ├── web_status.cpp/.h        # Web 状态页 + /api/speed
│   │   └── netmon.cpp/.h            # 网速采样
│   ├── partitions.csv
│   ├── platformio.ini
│   ├── sdkconfig.defaults
│   └── CMakeLists.txt
├── docs/
│   ├── portal-adaptation.md
│   └── hardware.md
├── LICENSE
└── README.md
```

---

## 常见问题

**Q: 手机连上热点但上不了网？**
A: 看灯色：橙闪=重连/认证中；红闪=认证失败或 DNS 不可达；绿常亮=在线。串口会打印 `[Portal]` 探测状态码与错误原因。

**Q: 为什么还要定期重认证？**
A: 长期复用同一 Portal 会话可能被上游限速/劣化，表现为网速从数百 KB/s 掉到几十 KB/s。定期轮换 MAC 重新 POST 登录可恢复；日志会打印 `定期强制重认证` 与 `新会话就绪`。

**Q: 实时网速一直为 0 或 `--`？**
A: 无手机流量时本就为 0；若一直无数据，检查串口是否有 `netmon: 网速采集就绪`，并确认手机确实经 ESP32 上网。

更多适配细节见 [`docs/portal-adaptation.md`](docs/portal-adaptation.md)。

---

## 许可证

[MIT](LICENSE) —— 请遵守所在学校的网络使用规定。
