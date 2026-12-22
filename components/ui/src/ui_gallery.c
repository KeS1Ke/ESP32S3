#include "ui_priv.h"

#include "esp_log.h"

static const char *TAG = "s3media_menu";

/* Fullscreen gallery: image fills the screen. K0 short returns, K0 long asks
   to delete; K1/K2 step, and a long press toggles zoom. No touch transport bar. */

void ui_gallery_show_placeholder(void)
{
    const bool portrait = ui_screen_h > ui_screen_w;
    ui_bind_rgb565(&ui_gallery_image_dsc,
                   (const uint16_t *)(portrait ? _binary_school_240x320_rgb565_start : _binary_school_320x240_rgb565_start),
                   portrait ? BOARD_LCD_NATIVE_WIDTH : BOARD_LCD_WIDTH,
                   portrait ? BOARD_LCD_NATIVE_HEIGHT : BOARD_LCD_HEIGHT);
    lv_image_set_src(ui_gallery_image, &ui_gallery_image_dsc);
    lv_obj_set_size(ui_gallery_image, ui_gallery_image_dsc.header.w, ui_gallery_image_dsc.header.h);
    ui_gallery_apply_scale();
    ui_gallery_shown_frame = 0;
    media_view_bound(-1);
}

void ui_gallery_apply_scale(void)
{
    if (!ui_gallery_image || ui_gallery_image_dsc.header.w == 0 || ui_gallery_image_dsc.header.h == 0) return;
    const int area_w = ui_screen_w;
    const int area_h = ui_screen_h;
    const uint32_t sx = (uint32_t)area_w * 256U / ui_gallery_image_dsc.header.w;
    const uint32_t sy = (uint32_t)area_h * 256U / ui_gallery_image_dsc.header.h;
    const uint32_t fit = sx < sy ? sx : sy;
    const uint32_t scale = ui_gallery_zoom ? fit * 384U / 256U : fit;
    lv_image_set_scale(ui_gallery_image, scale);
    lv_obj_align(ui_gallery_image, LV_ALIGN_CENTER, 0, 0);
}

void ui_create_gallery(void)
{
    const int box_w = ui_screen_w;
    const int box_h = ui_screen_h;
    const bool portrait = ui_screen_h > ui_screen_w;

    /* Pure black stage -- no header, no tool strip. */
    lv_obj_set_style_bg_color(ui_root, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_grad_dir(ui_root, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_bg_opa(ui_root, LV_OPA_COVER, 0);

    ui_bind_rgb565(&ui_gallery_image_dsc,
                   (const uint16_t *)(portrait ? _binary_school_240x320_rgb565_start : _binary_school_320x240_rgb565_start),
                   portrait ? BOARD_LCD_NATIVE_WIDTH : BOARD_LCD_WIDTH,
                   portrait ? BOARD_LCD_NATIVE_HEIGHT : BOARD_LCD_HEIGHT);

    ui_gallery_image = lv_image_create(ui_root);
    lv_image_set_src(ui_gallery_image, &ui_gallery_image_dsc);
    lv_obj_set_size(ui_gallery_image, ui_gallery_image_dsc.header.w, ui_gallery_image_dsc.header.h);
    ui_gallery_apply_scale();

    /* Compact Antigravity status badge. */
    ui_gallery_status = ui_label(ui_root, "", 12, 0xCCFF00);
    ui_pill_overlay(ui_gallery_status, LV_OPA_80, 6, 10, 4);
    lv_obj_align(ui_gallery_status, LV_ALIGN_BOTTOM_MID, 0, -8);

    ui_gallery_shown_frame = -1;
    media_view_request(box_w, box_h);
    /* The Video page leaves the shared view in VIDEO mode, so the Gallery has to
       claim PICTURE back on entry. */
    media_view_set_mode(MEDIA_VIEW_PICTURE);
    ESP_LOGI(TAG, "Gallery fullscreen (keys: K1/K2 step, long zoom; K0 back, long delete)");
}
