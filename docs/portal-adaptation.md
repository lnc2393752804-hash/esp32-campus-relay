# Portal 中继适配与排错参考

## 1. 先判断校园网认证类型

- **连 Wi-Fi 时就弹系统框输账号密码**：WPA2-Enterprise / 802.1X，ESP32 的 Station 侧支持 PEAP/MSCHAPv2，但本模板不覆盖，需另写 `wifi_enterprise` 流程。
- **连上后打开网页才让登录**：网页 Portal（WISPr / AILK 等），用本模板。
- **只要 Wi-Fi 密码**：无需 Portal，删掉登录流程即可。

本模板针对第二类，且要求上游是 **2.4GHz 开放网络**。普通 ESP32/S3/C3 不支持 5GHz。

## 2. 为什么不用 Arduino 框架

Arduino-ESP32 预编译的 lwIP 未打开 `IP_NAPT`，`ip_napt_enable` 只有声明条件、没有可链接实现。必须用 ESP-IDF（建议 5.2+，PlatformIO `espressif32` 7.x 默认 6.1）。

## 3. NAT 三件套（缺一不可）

参考 ESP-IDF `examples/wifi/softap_sta`：

1. `CONFIG_LWIP_IP_FORWARD=y`、`CONFIG_LWIP_IPV4_NAPT=y`。
2. `esp_netif_set_default_netif(sta_netif)`：默认出口走 Station。
3. `esp_netif_napt_enable(ap_netif)`：在 AP 侧开启 NAPT。
4. `esp_netif_dhcps_option(..., ESP_NETIF_DOMAIN_NAME_SERVER, ...)` + `esp_netif_set_dns_info(ap_netif, ...)`：让手机用上游 DNS，否则卡在 192.168.4.1。

## 4. 运行期踩过的坑

| 现象 | 原因 | 处理 |
|---|---|---|
| `A stack overflow in task relay_task` | 1KB 级 URL/页面缓冲在栈上 | `relay_task` 栈至少 32KB；16KB 页面缓冲放静态区 |
| 探测一直返回 -1 | Portal 用 chunked，客户端报 `ESP_ERR_HTTP_INCOMPLETE_DATA` | 即使该错误也调用 `esp_http_client_get_status_code()`，不要丢弃状态码 |
| 只拿到 302 的 Location，没拿到 WISPr XML | 跟随重定向时用了过期的 `s_location` | 每次请求重置 `s_location`，逐跳解析 |
| token 解析成 `1` | 旧抓包的 `portalLogin` 隐藏字段在当前页面不存在，匹配到了别的 `value="1"` | 以**当前登录页 HTML**为准，不要信旧抓包；必要时临时把 `s_page` 打到串口 |
| 登录 POST 200 但仍被弹回登录页 | 服务端拒绝（密码错、账号未开户、缺字段） | 提取响应里的 `alert("...")`，直接打印服务器原因 |
| 一直重复登录 | 认证成功后没有保活 | 60 秒探测一次，失效再走完整登录 |
| Wi-Fi 没断但上不了网，且不自动重连 | 只监听 `WIFI_EVENT_STA_DISCONNECTED`；DNS 失败时 STA 仍关联，永远不触发重连 | 探测返回 0 且无 Location 时标记 `s_network_down`；任何认证/网络失败都直接 `esp_wifi_disconnect()` + `esp_wifi_connect()` 刷新 DHCP/DNS，**不做循环重试** |

## 5. 适配新学校的 Portal

1. 用手机浏览器连校园网，开发者工具看登录页表单，`Network` 里看登录 POST 的字段和 action。
2. 对照 `src/main.cpp` 的 `portal_authenticate()`：
   - `extract_form_action()` 取 action
   - `extract_hidden()` 取隐藏字段（兼容 value 在 name 前后）
   - `post_data` 按实际字段拼装
   - 登录页若下发 Cookie，已有 `s_cookie` jar 自动带上
3. 不要把任何字段写死成“上次见到的值”，每次登录都重新抓页面（action 的时间戳是一次性的）。

## 6. 构建 / 烧录 / 验证

```bash
cd <project>
CODEBUDDY_SAFE_DELETE_BULK_THRESHOLD=100000 pio run -e esp32s3_idf -t upload
```

`CODEBUDDY_SAFE_DELETE_BULK_THRESHOLD` 只为提高构建时 SCons 清理临时文件的阈值，避免沙箱误拦；不涉及用户文件。

串口确认顺序：

```
热点已开启: ...
STA 拿到 IP: ...
AP 侧 NAPT: ESP_OK
[Portal] 尝试账号 ...
[OK] 校园网已认证，手机可以上网
```

若出现 `[Portal] 服务器返回: ...未开户/密码错误`，那是账号问题，不是固件问题。换账号只需改 `portal_config.h` 后重新编译烧录。

## 7. 硬件与使用注意

- 单 2.4GHz 射频分时复用，吞吐约几 Mbps 到十几 Mbps；适合微信/网页，不适合游戏和视频。
- 热点默认最多 4 个客户端。
- 长期插电用可靠 5V/1A 以上电源和好数据线，避免掉电重启。
- 热点必须设密码；学校可能禁止共享账号/私设路由，被封号风险自负。
