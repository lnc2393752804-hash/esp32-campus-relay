# 硬件说明

## 推荐板型

**ESP32-S3-DevKitC-1（N16R8，16MB Flash + 8MB PSRAM）**

- 板载 WS2812/SK6812 RGB 灯，数据脚通常为 **GPIO48**
- 2.4GHz Wi-Fi（不支持 5GHz）
- 本项目的分区表按 **16MB Flash** 设计

## Flash 容量要求

| Flash | 兼容性 |
|---|---|
| 16MB | ✅ 直接使用，分区表无需改动 |
| 8MB | ⚠️ 需自行修改 `partitions.csv`（缩小 app/storage）并调整 `platformio.ini` 的 `board_upload.flash_size` |
| 4MB 及以下 | ❌ 两个 4MB app 分区放不下，不推荐 |

## LED 数据脚修改

默认 GPIO48。若你的板子 RGB 灯接在其他脚，编辑 `firmware/src/led_status.cpp` 顶部：

```cpp
#define LED_GPIO  48    // 改成你的实际 GPIO
```

WS2812 编码用 IDF 内置 RMT 实现，无外部组件依赖。若灯不亮，依次检查：
1. 引脚号是否正确
2. 灯是 WS2812（GRB 序）还是 SK6812-RGB（RGB 序）——本项目按 GRB 编写
3. 供电是否充足（板载灯通常由 3.3V 供电）

## PSRAM

本项目默认**不启用 PSRAM**：现有功能内存占用约 19%（62KB / 320KB 内部 RAM），无需外部 RAM。若你要加图形界面等大内存功能，需先确认 eFuse 中 PSRAM 的 OCT/QUAD 模式，再在 `sdkconfig.defaults` 中开启，否则可能启动崩溃。

## 接线

使用板载资源时**无需任何外部接线**，仅需 USB 线供电和烧录。若外接 RGB 灯：

- 灯的数据输入脚 → 你配置的 `LED_GPIO`
- 灯的 VCC → 3.3V（勿接 5V 除非灯支持）
- 灯的 GND → GND

## 串口

- 波特率 115200
- Windows 端口形如 `COM10`，Linux/macOS 形如 `/dev/ttyUSB0` 或 `/dev/cu.usbserial-*`
- PlatformIO 会自动检测端口；多板环境在 `platformio.ini` 里手动指定 `upload_port` / `monitor_port`
