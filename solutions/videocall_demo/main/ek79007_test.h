/*
 * EK79007面板测试程序头文件
 */

#ifndef EK79007_TEST_H
#define EK79007_TEST_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 启动EK79007面板测试
 * 
 * 这个函数会：
 * 1. 按照官方demo的方式初始化EK79007面板
 * 2. 先开启GPIO 26背光控制
 * 3. 测试硬件图案显示（垂直/水平条纹）
 * 4. 测试软件绘制（8个彩色方块）
 * 
 * 这可以验证EK79007面板是否正常工作。
 */
void start_ek79007_test(void);

#ifdef __cplusplus
}
#endif

#endif // EK79007_TEST_H
