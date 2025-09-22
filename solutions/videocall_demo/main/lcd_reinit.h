/*
 * LCD重新初始化程序头文件
 */

#ifndef LCD_REINIT_H
#define LCD_REINIT_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动LCD重新初始化
 * 
 * 这个函数会：
 * 1. 测试硬件连接（复位和背光引脚）
 * 2. 强制重新配置GPIO
 * 3. 执行完整的复位序列
 * 4. 重新调用board_lcd_init()
 * 5. 测试重新初始化后的绘制功能
 * 
 * 用于解决LCD初始化不完整的问题。
 */
void start_lcd_reinit(void);

#ifdef __cplusplus
}
#endif

#endif // LCD_REINIT_H
