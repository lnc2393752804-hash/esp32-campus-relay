# 开源方案评估（2026-12-20）

评估目标：为当前 ESP32-S3 校园网 Portal 中继寻找高价值、低风险、与 ESP-IDF 6.1 + NAPT 架构兼容的开源库/工具/功能点。仅纳入真正采用的项目；未采用项注明原因，便于后续复查。

## 结论摘要

- **已采用（工具链）**：GitHub Actions + PlatformIO Core 构建流水线（`.github/workflows/build.yml`），每次推送自动从 `portal_config.example.h` 生成配置并执行 `pio run -e esp32s3_idf`，防止再出现“本地能编、仓库编不过”。
- **继续使用（框架内置，无需引入第三方）**：ESP-IDF 的 `esp_http_server`、`esp_http_client`、`esp_wifi`、`esp_netif`、lwIP NAPT、RMT（WS2812 状态灯）。均为 Espressif 官方维护（Apache-2.0），已随 ESP-IDF 6.1 固定版本，升级路径与现有 `sdkconfig.defaults` 一致。
- **明确不采用**：ESPAsyncWebServer、WiFiManager、Improv Wi-Fi、mDNS、Captive Portal（强制门户 DNS 劫持）、ArduinoJson、OTA。原因见下表。

## 候选项目逐项评估

| 项目 | 定位 | 维护状态（API 核验） | 许可证 | 兼容性 | 集成成本 / 风险 | 决策 |
|---|---|---|---|---|---|---|
| **PlatformIO + GitHub Actions**（官方 `platformio` pip 包 + `actions/cache`） | 云端构建校验 | PlatformIO 活跃；GitHub Actions 平台能力 | PlatformIO Apache-2.0；工作流文件为本仓库 MIT | 与现有 `firmware/platformio.ini` 完全一致 | 低：只新增一个 YAML，无固件改动；首次 CI 需下载框架（已加缓存） | **采用** |
| **Espressif ESP-IDF 内置组件**（`esp_http_server`/`esp_http_client`/`esp_wifi`/`esp_netif`/lwIP NAPT/RMT） | 当前固件全部核心能力 | 官方持续维护，本地固定 6.1.0 | Apache-2.0 | 原生 | 已集成，无新增成本 | **继续使用** |
| **ESP-IDF `examples/wifi/softap_sta`** | NAPT + DNS 转发参考实现 | 随 IDF 维护 | Apache-2.0 | 原生 | 已在 `docs/portal-adaptation.md` 引用，仅作参考 | 参考，不复制 |
| **ESPAsyncWebServer**（`mathieucarbou/ESPAsyncWebServer`、`me-no-dev/ESPAsyncWebServer`） | 异步 HTTP/WebSocket 服务器 | 两个仓库均已 **archived**（最后推送 2025-01） | LGPL-3.0 | 可编译但非必需；需引入第三方组件并替换现有 `esp_http_server` | 中高：归档无人维护、LGPL 合规负担、与当前 4 个同步端点收益极低 | **不采用** |
| **WiFiManager**（`tzapu/WiFiManager`） | 热点配网 + Captive Portal | 活跃（MIT） | MIT | **不兼容**：Arduino-ESP32 生态，依赖 Arduino WiFi 接口；本项目必须用 ESP-IDF 的 lwIP NAPT | 高：重写核心网络栈不现实 | **不采用** |
| **Improv Wi-Fi SDK C++**（`improv-wifi/sdk-cpp`） | BLE/串口配网协议 | 活跃（Apache-2.0） | Apache-2.0 | 与 ESP-IDF 兼容，但需引入 BLE 或串口配网协议栈 | 中：当前 SSID/账号固定写入 `portal_config.h`，3 台手机直接连固定热点，无配网需求；引入 BLE 增加 Flash/RAM 与攻击面 | **不采用** |
| **mDNS**（`espressif/esp-protocols` 的 `mdns` 组件） | 用 `ctv.local` 代替 `192.168.4.1` | 活跃（2026-12 仍有推送）；许可证需按组件确认 | 未确认统一根许可证 | 可集成，但 Android 各浏览器/版本对 `.local` 解析不一致；AP 侧当前把 DNS 转发给上游，额外处理 `.local` 与上游 DNS 的关系易引入解析问题 | 低到中：收益仅是少记一个 IP，三台已知手机直接收藏 `192.168.4.1` 即可 | **不采用** |
| **Captive Portal DNS 劫持**（ESP-IDF 示例思路） | 连热点自动弹状态页 | 示例随 IDF 维护 | Apache-2.0 | **与当前 DNS 转发冲突**：需要把 AP 客户端所有 DNS 查询劫持到 192.168.4.1，会破坏上游 DNS 转发/NAPT 上网 | 高：可能让手机解析不了外网域名 | **不采用** |
| **ArduinoJson**（`bblanchon/ArduinoJson`） | JSON 解析/生成 | 活跃（MIT） | MIT | 可用 | 低价值：当前只有 `/api/speed` 一个 200 字节级手写 JSON，无解析需求；引入模板库增加 Flash 与编译时间 | **不采用** |
| **OTA 升级**（`esp_https_ota` / Web 上传） | 免 USB 升级 | 官方组件 | Apache-2.0 | 分区表已预留 `ota_0/ota_1` | 中：用户已明确“不需要 OTA”；且需处理镜像签名/鉴权，安全面最大 | **不采用（按需求）** |
| **ESP32 端到端测试框架 / QEMU** | 自动回归 | 生态零散，QEMU 对 Wi-Fi/NAPT 支持不完整 | 不一 | 无法模拟真实校园网 Portal 与射频链路 | 高成本、低收益 | **不采用** |

## 已纳入的改进（对应本仓库改动）

1. `.github/workflows/build.yml`：push/PR 自动构建固件，模板配置编译验证。
2. `scripts/capture_serial.ps1`：UTF-8 串口抓取，支持 RTS 硬复位抓 t=0 启动日志与关键字过滤，替代临时 PowerShell 片段。
3. `scripts/flash_app.ps1`：固定只刷 app 分区 `0x10000`（保留 NVS 中的 MAC 轮换序号），避免误刷全片清掉配置。

> 说明：以上元数据通过 GitHub REST API 于 2026-12-20 核验（stars/pushed_at/archived/license）。第三方项目的维护状态与许可证可能变化，引入前应再次核对。
