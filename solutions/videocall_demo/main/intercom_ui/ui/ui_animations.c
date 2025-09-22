/*
 * SPDX-FileCopyrightText: 2024 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "ui.h"
#include "lvgl.h"

/**
 * @brief Simplified animation functions for SquareLine Demo
 * 
 * These functions provide basic animations without the resource tracking
 * that the original framework functions require.
 */

// Simple up animation - temporarily disabled for debugging
void demo_upanim_Animation(lv_obj_t *TargetObject, int delay)
{
    if (TargetObject == NULL) return;

    // Temporarily disable animation to check if layout works without it
    // Just ensure the object is visible and in its normal position
    if (TargetObject == ui_SquarelineDemoCall_Small_label_Elena ||
        TargetObject == ui_SquarelineDemoCall_Small_label_Incoming) {
        return;
    }
    lv_obj_clear_flag(TargetObject, LV_OBJ_FLAG_HIDDEN);
}

// Hour hand rotation animation
void demo_hour_Animation(lv_obj_t *TargetObject, int delay)
{
    if (TargetObject == NULL) return;
    
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, TargetObject);
    lv_anim_set_values(&anim, 0, 3600); // 360 degrees * 10
    lv_anim_set_time(&anim, 2000);
    lv_anim_set_delay(&anim, delay);
    lv_anim_set_exec_cb(&anim, (lv_anim_exec_xcb_t)lv_img_set_angle);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_in_out);
    lv_anim_start(&anim);
}

// Minute hand rotation animation
void demo_min_Animation(lv_obj_t *TargetObject, int delay)
{
    if (TargetObject == NULL) return;
    
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, TargetObject);
    lv_anim_set_values(&anim, 0, 3600); // 360 degrees * 10
    lv_anim_set_time(&anim, 1500);
    lv_anim_set_delay(&anim, delay);
    lv_anim_set_exec_cb(&anim, (lv_anim_exec_xcb_t)lv_img_set_angle);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_in_out);
    lv_anim_start(&anim);
}

// Second hand rotation animation
void demo_sec_Animation(lv_obj_t *TargetObject, int delay)
{
    if (TargetObject == NULL) return;
    
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, TargetObject);
    lv_anim_set_values(&anim, 0, 3600); // 360 degrees * 10
    lv_anim_set_time(&anim, 1000);
    lv_anim_set_delay(&anim, delay);
    lv_anim_set_exec_cb(&anim, (lv_anim_exec_xcb_t)lv_img_set_angle);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_in_out);
    lv_anim_set_repeat_count(&anim, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&anim);
}

// Scroll dot animation - temporarily disabled for debugging
void demo_scrolldot_Animation(lv_obj_t *TargetObject, int delay)
{
    if (TargetObject == NULL) return;

    // Temporarily disable animation to check if layout works without it
    if (TargetObject == ui_SquarelineDemoCall_Scrolldots_Scrolldots1) {
        return;
    }
    lv_obj_clear_flag(TargetObject, LV_OBJ_FLAG_HIDDEN);
}
