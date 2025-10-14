set(SRCS
    "webrtc.c"
    "main.c"
    "board.c"
    "media_sys.c"
    "esp_gmf_ns.c"
    "test_lcd_render.c"
    "direct_lcd_test.c"
    "simple_direct_lcd_test.c"
    "backlight_test.c"
    "ek79007_test.c"
    "multi_gpio_test.c"
    "simple_ek79007_test.c"
    "lcd_diagnostic.c"
    "lcd_reinit.c"
    "screen_brightness.c"
    "iot_client.c"
    "touch_keys.c"
    "physical_buttons.c"
    "message_led.c"
    "lvgl_home.c"
    "intercom_ui/intercom_ui.c"
    "intercom_ui/ui/ui.c"
    "intercom_ui/ui/ui_animations.c"
    "intercom_ui/ui/ui_clock_logic.c"
    "intercom_ui/ui/components/ui_comp_clock_dot.c"
    "intercom_ui/ui/components/ui_comp_hook.c"
    "intercom_ui/ui/components/ui_comp_scrolldots.c"
    "intercom_ui/ui/components/ui_comp_small_label.c"
    "intercom_ui/ui/fonts/ui_font_Number.c"
    "intercom_ui/ui/images/ui_img_avatar_png.c"
    "intercom_ui/ui/images/ui_img_clock_hour_png.c"
    "intercom_ui/ui/images/ui_img_clock_min_png.c"
    "intercom_ui/ui/images/ui_img_clock_sec_png.c"
    "intercom_ui/ui/images/ui_img_door_png.c"
    "intercom_ui/ui/images/ui_img_pattern_png.c"
    "intercom_ui/ui/images/ui_img_phone_png.c"
    "intercom_ui/ui/images/ui_img_sls_logo_png.c"
    "intercom_ui/ui/images/icons8_audio_50.c"
    "intercom_ui/ui/images/cell_0.c"
    "intercom_ui/ui/images/cell_1.c"
    "intercom_ui/ui/images/cell_2.c"
    "intercom_ui/ui/images/cell_3.c"
    "intercom_ui/ui/images/cell_4.c"
    "intercom_ui/ui/images/wifi_0.c"
    "intercom_ui/ui/images/wifi_1.c"
    "intercom_ui/ui/images/wifi_2.c"
    "intercom_ui/ui/images/wifi_3.c"
    "intercom_ui/ui/images/wifi_4.c"
    "intercom_ui/ui/images/net_eth.c"
    "intercom_ui/ui/images/background.c"
    "intercom_ui/ui/screens/ui_SmartGadgetCall.c"
    "intercom_ui/ui/screens/ui_SmartGadgetClock.c"
    "intercom_ui/ui/screens/ui_SmartGadgetSplash.c"
    "intercom_ui/fonts/esp_brookesia_font_chinese_16.c"
    "intercom_ui/fonts/esp_brookesia_font_chinese_20.c"
    "intercom_ui/fonts/esp_brookesia_font_chinese_24.c"
)

idf_component_register(
    SRCS ${SRCS}
    EMBED_TXTFILES "ring.aac" "pair_success.aac" "door.aac" "beep.aac" "alarm.aac"
    INCLUDE_DIRS "." "intercom_ui" "intercom_ui/ui" "intercom_ui/ui/components"
)

# Enable OPUS codec support (requires larger stack for encoder/decoder)
target_compile_definitions(${COMPONENT_LIB} PRIVATE WEBRTC_SUPPORT_OPUS)

# Mirror lvgl_demo_v8: ensure LVGL includes resolve via <lvgl.h>
idf_component_get_property(LVGL_LIB lvgl__lvgl COMPONENT_LIB)
if(LVGL_LIB)
    target_compile_options(${LVGL_LIB}
        PRIVATE
            -DLV_LVGL_H_INCLUDE_SIMPLE
    )
endif()
