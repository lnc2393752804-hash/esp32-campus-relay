#pragma once

#include <string>

/* Bark(iOS) 推送渠道：走 HTTPS POST 到 Bark 服务端，由 APNs 送达 iPhone 通知栏。 */

namespace bark {

/* 发送一条通知。
 * server:    服务端根地址，留空则使用官方 https://api.day.app
 * device_key: Bark App 里复制的设备 key
 * title/body: 标题与正文（UTF-8）
 * group:     通知分组，可留空
 * 返回 true 表示服务端返回 200。 */
bool send(const std::string &server, const std::string &device_key,
          const std::string &title, const std::string &body,
          const std::string &group);

/* 把 Markdown 文本转成适合通知栏的纯文本（去掉 # / > 标记，压缩空行）。 */
std::string plain_text(const std::string &md);

}  // namespace bark
