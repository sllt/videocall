/* General settings

   This example code is in the Public Domain (or CC0 licensed, at your option.)

   Unless required by applicable law or agreed to in writing, this
   software is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR
   CONDITIONS OF ANY KIND, either express or implied.
*/

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Board name setting refer to `codec_board` README.md for more details
 */
#define TEST_BOARD_NAME "ESP32_P4_DEV_V14_JD9165"

/**
 * @brief Touch key GPIO definitions (FTC334B outputs, low level active)
 */
#define TOUCH_KEY_GPIO_D0 47
#define TOUCH_KEY_GPIO_D1 46
#define TOUCH_KEY_GPIO_D2 45
#define TOUCH_KEY_GPIO_D3 44

/**
 * @brief Buzzer GPIO (active high)
 */
#define BEEPER_GPIO 43

/**
 * @brief Power hold/control GPIO (set low on boot)
 */
#define POWER_CTRL_GPIO 5

/**
 * @brief Message indicator LED GPIO
 */
#define MESSAGE_LED_GPIO 48

/**
 * @brief  Video resolution settings
 */
#define VIDEO_WIDTH  1024
#define VIDEO_HEIGHT 600
#define VIDEO_FPS    10

/**
 * @brief  Set for wifi ssid
 */
#define WIFI_SSID     "YR-CPE-2.4G-79E6"
// #define WIFI_SSID     "Parrot"

/**
 * @brief  Set for wifi password
 */
#define WIFI_PASSWORD "12345678"

/**
 * @brief  Whether enable data channel
 */
#define DATA_CHANNEL_ENABLED (true)

/**
 * @brief  GPIO for ring button
 *
 * @note  When use ESP32P4-Fuction-Ev-Board, GPIO35(boot button) is connected RMII_TXD1
 *        When enable `NETWORK_USE_ETHERNET` will cause socket error
 *        User must replace it to a unused GPIO instead (like GPIO27)
 */
#define VIDEO_CALL_RING_BUTTON  35

/**
 * @brief Additional physical buttons (active low inputs)
 */
#define PHYSICAL_BUTTON_GPIO_0 2
#define PHYSICAL_BUTTON_GPIO_1 3
#define PHYSICAL_BUTTON_GPIO_2 4

/**
 * @brief 315 MHz decoder data GPIOs
 */
#define RF315_GPIO_D3 20
#define RF315_GPIO_D2 21
#define RF315_GPIO_D1 22
#define RF315_GPIO_D0 23

#ifdef __cplusplus
}
#endif
