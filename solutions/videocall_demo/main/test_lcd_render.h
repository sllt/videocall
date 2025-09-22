/*
 * LCD渲染测试程序头文件
 */

#ifndef TEST_LCD_RENDER_H
#define TEST_LCD_RENDER_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动LCD渲染测试
 * 
 * 这个函数会创建一个测试任务，循环显示不同的测试图案：
 * - 纯色图案（红、绿、蓝、白）
 * - 水平条纹
 * - 垂直条纹  
 * - 棋盘图案
 * - 颜色渐变
 * 
 * 每个图案显示3秒，然后自动切换到下一个图案。
 * 这可以帮助验证LCD渲染功能是否正常工作。
 */
void start_lcd_render_test(void);

#ifdef __cplusplus
}
#endif

#endif // TEST_LCD_RENDER_H
