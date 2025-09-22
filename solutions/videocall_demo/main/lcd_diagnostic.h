/*
 * LCD详细诊断程序头文件
 */

#ifndef LCD_DIAGNOSTIC_H
#define LCD_DIAGNOSTIC_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动LCD详细诊断
 * 
 * 这个函数会逐步检查LCD的各个环节：
 * 1. LCD句柄状态
 * 2. GPIO状态（复位和背光）
 * 3. LCD面板基本功能（显示开关、颜色反转）
 * 4. 内存分配测试
 * 5. 绘制API测试（不同位置、不同大小）
 * 6. 全屏绘制测试
 * 
 * 帮助定位LCD显示问题的具体原因。
 */
void start_lcd_diagnostic(void);

#ifdef __cplusplus
}
#endif

#endif // LCD_DIAGNOSTIC_H
