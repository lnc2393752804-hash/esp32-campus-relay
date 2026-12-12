# 贡献指南

感谢你考虑改进本项目。为保证代码质量和凭证安全，请遵守以下约定。

## 提交前的安全检查（强制）

本项目处理校园网账号与推送密钥，任何 PR 都必须通过：

1. **`portal_config.h` 绝不提交**。仓库中只有 `portal_config.example.h`。若你不小心提交了自己的账号密码，请立即修改密码并告知维护者删除该提交（Git 历史里的泄露无法通过新提交撤销）。
2. **日志脱敏**：新增日志时，账号打印前须经 `mask_account()` 处理；手机号/敏感文本经 `mask_phone_in_text()`；热点密码一律显示为「已隐藏」。
3. **不要提交** `*.log`、串口抓包、`.pio/` 构建产物、`.bin` 固件、NVS 导出。
4. 提交前运行一次自检：

```bash
grep -rniE "1[3-9][0-9]{9}|CHANGE_ME|你的真实" firmware/src/portal_config.h
# 除 CHANGE_ME 占位符外，不应出现任何真实手机号
```

## 开发环境

- PlatformIO Core 6.x + `espressif32` platform（内含 ESP-IDF）
- Linux/macOS/Windows 均可；Windows 上串口号形如 `COM9`

```bash
cd firmware
cp src/portal_config.example.h src/portal_config.h   # 首次
pio run -e esp32s3_idf
```

## 改动范围约定

| 文件 | 说明 |
|---|---|
| `main.cpp` | Portal 认证状态机。改动需保证 60 秒保活和断线重连逻辑不被破坏 |
| `led_status.cpp` | LED 状态灯。低优先级任务，不要在此做阻塞操作 |
| `web_status.cpp` / `web_config.cpp` | 共用单个 httpd 实例（80 端口），新增 URI 需同步调整 `max_uri_handlers` |
| `daily_push.cpp` | 推送任务。涉及 HTTPS，注意堆内存峰值 |
| `portal_config.example.h` | 新增配置项时同步补到模板，并保持占位符风格 |

## 提交 PR 的步骤

1. Fork 仓库，从 `main` 分支创建特性分支。
2. 提交信息简短明确，例如 `fix(led): 修正红闪占空比`。
3. 描述改动动机、验证方法，以及是否涉及配置/分区表变更。
4. 若改动了分区表或 sdkconfig，请说明对现有设备的影响（是否需要整片重刷）。
5. 确认 CI/本地编译通过后再发 PR。

## 问题反馈

用 Issue 模板反馈，尽量附上：芯片型号、Flash 大小、ESP-IDF/PlatformIO 版本、**脱敏后**的串口日志。

## 行为准则

- 尊重他人，不进行人身攻击。
- 不提交任何可用于攻击他人网络的代码或配置。
- 遵守 MIT 许可证与所在学校的网络规定。
