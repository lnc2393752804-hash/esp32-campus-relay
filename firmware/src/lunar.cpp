#include "lunar.h"

/* 1900-2100 农历数据表，每位含义见标准 lunarInfo 算法。
   位 16-19 闰月大小，位 5-15 每月大小，低 4 位闰月月份。 */
static const unsigned int LUNAR_INFO[] = {
0x04bd8,0x04ae0,0x0a570,0x054d5,0x0d260,0x0d950,0x16554,0x056a0,0x09ad0,0x055d2,
0x04ae0,0x0a5b6,0x0a4d0,0x0d250,0x1d255,0x0b540,0x0d6a0,0x0ada2,0x095b0,0x14977,
0x04970,0x0a4b0,0x0b4b5,0x06a50,0x06d40,0x1ab54,0x02b60,0x09570,0x052f2,0x04970,
0x06566,0x0d4a0,0x0ea50,0x06e95,0x05ad0,0x02b60,0x186e3,0x092e0,0x1c8d7,0x0c950,
0x0d4a0,0x1d8a6,0x0b550,0x056a0,0x1a5b4,0x025d0,0x092d0,0x0d2b2,0x0a950,0x0b557,
0x06ca0,0x0b550,0x15355,0x04da0,0x0a5b0,0x14573,0x052b0,0x0a9a8,0x0e950,0x06aa0,
0x0aea6,0x0ab50,0x04b60,0x0aae4,0x0a570,0x05260,0x0f263,0x0d950,0x05b57,0x056a0,
0x096d0,0x04dd5,0x04ad0,0x0a4d0,0x0d4d4,0x0d250,0x0d558,0x0b540,0x0b6a0,0x195a6,
0x095b0,0x049b0,0x0a974,0x0a4b0,0x0b27a,0x06a50,0x06d40,0x0af46,0x0ab60,0x09570,
0x04af5,0x04970,0x064b0,0x074a3,0x0ea50,0x06b58,0x055c0,0x0ab60,0x096d5,0x092e0,
0x0c960,0x0d954,0x0d4a0,0x0da50,0x07552,0x056a0,0x0abb7,0x025d0,0x092d0,0x0cab5,
0x0a950,0x0b4a0,0x0baa4,0x0ad50,0x055d9,0x04ba0,0x0a5b0,0x15176,0x052b0,0x0a930,
0x07954,0x06aa0,0x0ad50,0x05b52,0x04b60,0x0a6e6,0x0a4e0,0x0d260,0x0ea65,0x0d530,
0x05aa0,0x076a3,0x096d0,0x04bd7,0x04ad0,0x0a4d0,0x1d0b6,0x0d250,0x0d520,0x0dd45,
0x0b5a0,0x056d0,0x055b2,0x049b0,0x0a577,0x0a4b0,0x0aa50,0x1b255,0x06d20,0x0ada0,
0x14b63,0x09370,0x049f8,0x04970,0x064b0,0x168a6,0x0ea50,0x06aa0,0x1a6c4,0x0aae0,
0x0a2e0,0x0d2e3,0x0c960,0x0d557,0x0d4a0,0x0da50,0x05d55,0x056a0,0x0a6d0,0x055d4,
0x052d0,0x0a9b8,0x0a950,0x0b4a0,0x0b6a6,0x0ad50,0x055a0,0x0aba4,0x0a5b0,0x052b0,
0x0b273,0x06930,0x07337,0x06aa0,0x0ad50,0x14b55,0x04b60,0x0a570,0x054e4,0x0d160,
0x0e968,0x0d520,0x0daa0,0x16aa6,0x056d0,0x04ae0,0x0a9d4,0x0a2d0,0x0d150,0x0f252,
0x0d520
};

#define BASE_YEAR 1900

/* 返回农历 y 年总天数 */
static int lunar_year_days(int y) {
    int i = y - BASE_YEAR;
    if (i < 0 || i >= (int)(sizeof(LUNAR_INFO) / sizeof(LUNAR_INFO[0]))) return 0;
    int days = 365;
    unsigned int info = LUNAR_INFO[i];
    for (int m = 0x8000; m > 0x8; m >>= 1) days += (info & m) ? 1 : 0;
    int leap = info & 0xf;
    if (leap) {
        days += 29;
        if (info & 0x10000) days += 1;
    }
    return days;
}

/* 闰哪个月，0 表示不闰 */
static int leap_month(int y) {
    int i = y - BASE_YEAR;
    if (i < 0 || i >= (int)(sizeof(LUNAR_INFO) / sizeof(LUNAR_INFO[0]))) return 0;
    return LUNAR_INFO[i] & 0xf;
}

/* 农历 y 年闰月天数 */
static int leap_days(int y) {
    int i = y - BASE_YEAR;
    if (i < 0 || i >= (int)(sizeof(LUNAR_INFO) / sizeof(LUNAR_INFO[0]))) return 0;
    unsigned int info = LUNAR_INFO[i];
    if (!(info & 0xf)) return 0;
    return (info & 0x10000) ? 30 : 29;
}

/* 农历 y 年 m 月天数 */
static int month_days(int y, int m) {
    int i = y - BASE_YEAR;
    if (i < 0 || i >= (int)(sizeof(LUNAR_INFO) / sizeof(LUNAR_INFO[0]))) return 0;
    unsigned int info = LUNAR_INFO[i];
    return (info & (0x10000 >> m)) ? 30 : 29;
}

/* 公历 y 年 1 月 1 日距离 1900-01-31(农历正月初一) 的天数 */
static int days_from_base(int y) {
    /* 1900-01-31 是农历 1900 年正月初一，偏移 30 天 */
    long offset = 0;
    for (int yy = BASE_YEAR; yy < y; yy++) offset += lunar_year_days(yy);
    return (int)offset - 30;
}

static bool is_leap_solar(int y) {
    return (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
}

static int solar_month_days(int y, int m) {
    static const int md[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (m == 2 && is_leap_solar(y)) return 29;
    return md[m - 1];
}

bool solar_to_lunar(int year, int month, int day, LunarDate &out) {
    if (year < BASE_YEAR || year > 2100 || month < 1 || month > 12 ||
        day < 1 || day > solar_month_days(year, month)) return false;

    /* 以 1900-01-31 为第 0 天 */
    long days = 0;
    for (int yy = BASE_YEAR; yy < year; yy++) {
        days += is_leap_solar(yy) ? 366 : 365;
    }
    for (int mm = 1; mm < month; mm++) {
        days += solar_month_days(year, mm);
    }
    days += day - 31;  /* 相对 1900-01-31 */

    int ly = BASE_YEAR;
    while (ly <= 2100) {
        int yd = lunar_year_days(ly);
        if (days < yd) break;
        days -= yd;
        ly++;
    }
    if (ly > 2100) return false;

    int lm = 1;
    int leap = leap_month(ly);
    bool is_leap = false;
    while (lm <= 12) {
        int md = month_days(ly, lm);
        if (days < md) break;
        days -= md;
        /* 正常月过完后，若该月后有闰月则先过闰月 */
        if (leap == lm) {
            int ld = leap_days(ly);
            if (days < ld) { is_leap = true; break; }
            days -= ld;
        }
        lm++;
    }
    if (lm > 12) { lm = 12; }

    out.year = ly;
    out.month = is_leap ? -lm : lm;
    out.day = (int)days + 1;
    return true;
}

const char *lunar_festival(int year, int month, int day) {
    LunarDate l;
    if (!solar_to_lunar(year, month, day, l)) return nullptr;
    if (l.month < 0) return nullptr;  /* 闰月不报节日 */
    int m = l.month, d = l.day;
    if (m == 1 && d == 1) return "春节";
    if (m == 1 && d == 15) return "元宵节";
    if (m == 5 && d == 5) return "端午节";
    if (m == 7 && d == 7) return "七夕";
    if (m == 7 && d == 15) return "中元节";
    if (m == 8 && d == 15) return "中秋节";
    if (m == 9 && d == 9) return "重阳节";
    /* 除夕：农历腊月最后一天 */
    if (m == 12) {
        int last = month_days(l.year, 12);
        if (d == last) return "除夕";
    }
    return nullptr;
}

const char *solar_festival(int month, int day) {
    if (month == 1 && day == 1) return "元旦";
    if (month == 2 && day == 14) return "情人节";
    if (month == 3 && day == 8) return "妇女节";
    if (month == 3 && day == 12) return "植树节";
    if (month == 4 && day == 1) return "愚人节";
    if (month == 5 && day == 1) return "劳动节";
    if (month == 5 && day == 4) return "青年节";
    if (month == 6 && day == 1) return "儿童节";
    if (month == 7 && day == 1) return "建党节";
    if (month == 8 && day == 1) return "建军节";
    if (month == 9 && day == 10) return "教师节";
    if (month == 10 && day == 1) return "国庆节";
    if (month == 12 && day == 24) return "平安夜";
    if (month == 12 && day == 25) return "圣诞节";
    return nullptr;
}
