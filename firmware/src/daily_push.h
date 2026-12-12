#pragma once

/* 每日推送模块：NTP 对时 + 每天8点拉昨日新闻 + 判断节日/生日 + Server酱推微信。 */

namespace daily_push {

void init();

/* 供主循环周期性调用（内部自己去判断时间和防重复） */
void tick();

/* 手动触发一次推送（Web 页面"立即测试"用），异步执行 */
void trigger_test();

}  // namespace daily_push
