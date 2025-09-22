/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动真实时钟功能
 * 
 * 启动定时器，每秒更新时钟显示为真实时间
 */
void ui_clock_start_real_time(void);

/**
 * @brief 停止真实时钟功能
 * 
 * 停止时钟更新定时器
 */
void ui_clock_stop_real_time(void);

/**
 * @brief 设置时区
 * 
 * @param timezone 时区字符串，例如 "CST-8" 表示中国标准时间
 */
void ui_clock_set_timezone(const char *timezone);

/**
 * @brief 初始化SNTP时间同步
 * 
 * 配置NTP服务器并启动时间同步
 */
void ui_clock_init_sntp(void);

/**
 * @brief 检查时间是否已同步
 * 
 * @return true 如果时间已从NTP服务器同步
 * @return false 如果时间尚未同步
 */
bool ui_clock_is_time_synced(void);

#ifdef __cplusplus
}
#endif
