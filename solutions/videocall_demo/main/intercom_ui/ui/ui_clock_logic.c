/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ui.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include <time.h>
#include <sys/time.h>

static const char *TAG = "UI_CLOCK";
static lv_timer_t *clock_timer = NULL;

// 前向声明
void ui_clock_set_timezone(const char *timezone);

/**
 * @brief 生成中文日期字符串
 * @param timeinfo 时间信息结构体
 * @param buffer 输出缓冲区
 * @param buffer_size 缓冲区大小
 */
static void generate_chinese_date(struct tm *timeinfo, char *buffer, size_t buffer_size)
{
    // 星期数组
    const char *weekdays[] = {
        "星期日", "星期一", "星期二", "星期三",
        "星期四", "星期五", "星期六"
    };

    // 生成中文日期格式：X月X日 星期X
    snprintf(buffer, buffer_size, "%d月%d日 %s",
             timeinfo->tm_mon + 1,  // 月份（0-11转换为1-12）
             timeinfo->tm_mday,     // 日期
             weekdays[timeinfo->tm_wday]); // 星期
}
static bool timezone_set = false;

/**
 * @brief 更新时钟显示的真实时间
 */
static void update_real_time_display(lv_timer_t *timer)
{
    time_t now;
    struct tm timeinfo;

    // 获取当前时间
    time(&now);
    localtime_r(&now, &timeinfo);

    ESP_LOGD(TAG, "Updating clock display: %02d:%02d:%02d",
             timeinfo.tm_hour, timeinfo.tm_min, timeinfo.tm_sec);
    
    // 更新数字时钟显示
    if (ui_SquarelineDemoClock_Label_Clock_Number != NULL) {
        char time_str[32];
        strftime(time_str, sizeof(time_str), "%H:%M", &timeinfo);
        lv_label_set_text(ui_SquarelineDemoClock_Label_Clock_Number, time_str);
    }
    
    // 更新日期显示
    if (ui_SquarelineDemoClock_Small_label_Date != NULL) {
        char date_str[64];
        // 使用中文格式：X月X日 星期X
        generate_chinese_date(&timeinfo, date_str, sizeof(date_str));
        lv_label_set_text(ui_SquarelineDemoClock_Small_label_Date, date_str);
        ESP_LOGD(TAG, "Updated Chinese date display: %s", date_str);
    }
    
    // 更新模拟时钟指针角度
    if (ui_SquarelineDemoClock_Image_Hour != NULL) {
        // 时针角度：12小时制，每小时30度，加上分钟的偏移
        int hour_angle = ((timeinfo.tm_hour % 12) * 30 + timeinfo.tm_min / 2) * 10;
        lv_img_set_angle(ui_SquarelineDemoClock_Image_Hour, hour_angle);
    }
    
    if (ui_SquarelineDemoClock_Image_Min != NULL) {
        // 分针角度：每分钟6度
        int min_angle = timeinfo.tm_min * 6 * 10;
        lv_img_set_angle(ui_SquarelineDemoClock_Image_Min, min_angle);
    }
    
    if (ui_SquarelineDemoClock_Image_Sec != NULL) {
        // 秒针角度：每秒6度
        int sec_angle = timeinfo.tm_sec * 6 * 10;
        lv_img_set_angle(ui_SquarelineDemoClock_Image_Sec, sec_angle);
    }
}

/**
 * @brief 启动真实时钟功能
 */
void ui_clock_start_real_time(void)
{
    ESP_LOGI(TAG, "Starting real-time clock display");

    // 设置时区为中国标准时间
    ui_clock_set_timezone("CST-8");

    // 如果系统时间未设置，设置一个合理的默认时间
    time_t now;
    time(&now);
    if (now < 1000000000) { // 如果时间小于这个值，说明未设置
        // 设置默认时间为 2024年1月6日 14:30:00
        struct tm default_time = {
            .tm_sec = 0,
            .tm_min = 30,
            .tm_hour = 14,
            .tm_mday = 6,
            .tm_mon = 0,  // 0 = January
            .tm_year = 124, // 2024 - 1900
            .tm_wday = 6,   // Saturday
            .tm_yday = 5,   // 6th day of year
            .tm_isdst = 0
        };

        time_t default_timestamp = mktime(&default_time);
        struct timeval tv = { .tv_sec = default_timestamp, .tv_usec = 0 };
        settimeofday(&tv, NULL);

        ESP_LOGI(TAG, "Set default time to 2024-01-06 14:30:00");
    }

    // 创建定时器，每秒更新一次
    if (clock_timer == NULL) {
        clock_timer = lv_timer_create(update_real_time_display, 1000, NULL);

        // 立即更新一次显示
        update_real_time_display(clock_timer);
    }
}

/**
 * @brief 停止真实时钟功能
 */
void ui_clock_stop_real_time(void)
{
    if (clock_timer != NULL) {
        lv_timer_del(clock_timer);
        clock_timer = NULL;
        ESP_LOGI(TAG, "Real-time clock display stopped");
    }
}

/**
 * @brief 设置时区
 */
void ui_clock_set_timezone(const char *timezone)
{
    setenv("TZ", timezone, 1);
    tzset();
    ESP_LOGI(TAG, "Timezone set to: %s", timezone);
}

/**
 * @brief 初始化SNTP时间同步
 */
void ui_clock_init_sntp(void)
{
    ESP_LOGI(TAG, "Initializing SNTP");
    
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_setservername(1, "time.nist.gov");
    esp_sntp_init();
    
    // 设置时区为中国标准时间
    ui_clock_set_timezone("CST-8");
}

/**
 * @brief 检查时间是否已同步
 */
bool ui_clock_is_time_synced(void)
{
    time_t now = 0;
    time(&now);
    return (now > 1000000000); // 如果时间大于这个值，说明已经同步
}
