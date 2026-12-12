#pragma once

/* 精简农历转换：支持 1900-2100 年公历<->农历，用于判断农历生日和传统节日。 */

struct LunarDate {
    int year;
    int month;   /* 1-12, 负数表示闰月 */
    int day;     /* 1-30 */
};

/* 公历 -> 农历 */
bool solar_to_lunar(int year, int month, int day, LunarDate &out);

/* 取某公历日期对应的农历节日名（春节/元宵/端午/七夕/中元/中秋/重阳/除夕），无则返回空串 */
const char *lunar_festival(int year, int month, int day);

/* 取某公历日期对应的固定公历节日名（元旦/劳动节/国庆等），无则返回空串 */
const char *solar_festival(int month, int day);
